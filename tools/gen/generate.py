"""Generates C for every function of the game.

Each guest function becomes `void F_xxxxxxxx(Cpu* c)`: branches inside it are gotos, direct calls
are real C calls (followed by a check that the callee returned where the guest expects; if not,
control unwinds to the runtime, which looks up c->pc), returns are real C returns, jump tables are
switches. Output is split into units of about 5 MB for the compiler.

Usage: python3 generate.py <extract dir> <functions.csv> <out dir> [extra_entries.txt]
"""
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decode  # noqa: E402
import emit  # noqa: E402
import regs  # noqa: E402

UNIT_BYTES = 5 * 1024 * 1024


def fname(addr):
    return 'F_%08X' % addr


class FnHooks:
    def __init__(self, prog, fn, stats):
        self.prog = prog
        self.fn = fn
        self.stats = stats

    def leave(self, e, target_expr):
        e.line(regs.sync_out())
        e.line('c->pc = %s; return;' % target_expr)

    def tail(self, e, target):
        e.line(regs.sync_out())
        e.line('%s(c); return;' % fname(target & ~1))
        self.stats['tailcalls'] += 1

    def branch(self, e, target):
        if target in self.fn.insns and (target != self.fn.addr or True):
            e.line('goto L_%08X;' % target)
        elif target in self.prog.entries:
            self.tail(e, target)
        else:
            self.unknown(e, 'branch to undecoded %08X' % target)

    def call(self, e, target, ret):
        if e.ins.addr in self.fn.tables:   # blx __ARM_common_switch8: a byte jump table
            targets = self.fn.tables[e.ins.addr]
            n = len(targets) - 1
            e.line('{ u32 sw_i = r3 < %du ? r3 : %du;' % (n, n))
            e.line('  r3 = (u32)rd8(%s + sw_i); r12 = %s + 2u * r3;'
                   % (emit.h((ret & ~1) + 1), emit.h(ret)))
            e.line('  switch (sw_i) {')
            for k, (x, _) in enumerate(targets):
                if x in self.fn.insns:
                    e.line('    case %d: goto L_%08X;' % (k, x))
            e.line('    default: break;')
            e.line('  } }')
            self.unknown(e, 'switch8 table %08X out of range' % e.ins.addr)
            self.stats['tables'] += 1
            return
        a = target & ~1
        if e.ins.addr in self.fn.tables and a in self.prog.slot_helpers:
            # float library helper that returns to call + 8 + 4k (decode.find_slot_helpers)
            e.line(regs.sync_out())
            e.line('%s(c);' % fname(a))
            e.line(regs.sync_in())
            e.line('switch (c->pc) {')
            for x, _ in self.fn.tables[e.ins.addr]:
                if x in self.fn.insns:
                    e.line('  case %s: goto L_%08X;' % (emit.h(x), x))
            e.line('  default: break;')
            e.line('}')
            self.unknown(e, 'slot helper returned outside its slots')
            self.stats['slot_calls'] += 1
            return
        e.line(regs.sync_out())
        if a in self.prog.entries:
            e.line('%s(c);' % fname(a))
        else:
            e.line('msr_call_indirect(c, %s);' % emit.h(target))
            self.stats['calls_to_unknown'] += 1
        e.line('if (__builtin_expect(c->pc != %s, 0)) { msr_unwind(c, %s, %s); return; }'
               % (emit.h(ret), emit.h(e.ins.addr), emit.h(ret)))
        e.line(regs.sync_in())

    def call_indirect(self, e, t, ret):
        e.line(regs.sync_out())
        e.line('msr_call_indirect(c, %s);' % t)
        e.line('if (__builtin_expect(c->pc != %s, 0)) { msr_unwind(c, %s, %s); return; }'
               % (emit.h(ret), emit.h(e.ins.addr), emit.h(ret)))
        e.line(regs.sync_in())
        self.stats['icalls'] += 1

    def bx(self, e, t, is_lr):
        if is_lr:
            self.leave(e, t)
        else:
            e.line(regs.sync_out())
            e.line('msr_jump_indirect(c, %s); return;' % t)
            self.stats['ijumps'] += 1

    def write_pc(self, e, t, is_load):
        addr = e.ins.addr
        if addr in self.fn.tables:
            targets = sorted({x for x, _ in self.fn.tables[addr]})
            e.line('switch (%s) {' % t)
            for x in targets:
                if x in self.fn.insns:
                    e.line('  case %s: goto L_%08X;' % (emit.h(x), x))
            e.line('  default: break;')
            e.line('}')
            self.unknown(e, 'jump table %08X out of range' % addr)
            self.stats['tables'] += 1
            return
        if not is_load and decode.is_lr_call(e.ins, self.prog):
            self.call_indirect(e, t, e.ins.addr + 4)
            self.stats['lr_calls'] += 1
            return
        if not is_load and not e.ins.thumb:
            t = '(%s & ~3u)' % t
        ins = e.ins
        from_stack = ins.id in (emit.A.ARM_INS_POP, emit.A.ARM_INS_LDM) or (
            ins.id == emit.A.ARM_INS_LDR and ins.operands[1].type == emit.A.ARM_OP_MEM and
            ins.operands[1].mem.base == emit.A.ARM_REG_SP)
        if is_load and from_stack:
            self.leave(e, t)   # pop {pc} / ldr pc, [sp], #4: a return
        elif is_load:
            # A load into pc that is not a pop and not a detected table: try this function's
            # block starts first (an undetected jump table), otherwise leave through the runtime.
            self.switch_leaders(e, t)
            e.line(regs.sync_out())
            e.line('msr_jump_indirect(c, %s); return;' % t)
            self.stats['ijumps'] += 1
        else:
            # mov pc, lr is a return; anything else goes through the runtime.
            if e.ins.id == emit.A.ARM_INS_MOV and e.ins.operands[1].type == emit.A.ARM_OP_REG and \
                    e.ins.operands[1].reg == emit.A.ARM_REG_LR:
                self.leave(e, t)
            else:
                e.line(regs.sync_out())
                e.line('msr_jump_indirect(c, %s); return;' % t)
                self.stats['ijumps'] += 1

    def switch_leaders(self, e, t):
        targets = sorted(self.fn.leaders & set(self.fn.insns))
        e.line('switch (%s) {' % t)
        for x in targets:
            e.line('  case %s: goto L_%08X;' % (emit.h(x | (1 if self.fn.thumb else 0)), x))
        e.line('  default: break;')
        e.line('}')
        self.stats['leader_switches'] += 1

    def svc(self, e, imm):
        nxt = (e.ins.addr + e.ins.size) | (1 if e.ins.thumb else 0)
        e.line(regs.sync_out())
        e.line('c->pc = %s; msr_svc(c, 0x%X);' % (emit.h(nxt), imm))
        e.line(regs.sync_in())
        self.stats['svc'] += 1

    def unknown(self, e, what):
        e.line(regs.sync_out())
        e.line('msr_unknown(c, %s, "%s"); return;' % (emit.h(e.ins.addr), what))


# Instructions given their own C instead of the translation: the frame rate (port menu, 30 or 60).
# The game advances by the measured time between frames, so 60 needs only a shorter frame limit
# and three interface updates that step by a constant 1/30 s to take the measured time instead.
# Addresses and the facts behind them: gminustwo/msr2ds src/msr/frame_rate.h (read as reference);
# checked against our own translation (unit_001.c: cmp r0, #0x21 at 0x156484).
# Game-specific instruction replacements: address -> C lines; PATCH_EXPECT names the mnemonic
# each one replaces (checked). None yet for SM3DL.
PATCHES = {
    # The resident heap (created at 0x101D5C, 3.3 MB on the 3DS): 8 MB. Before runtime/os/file_cache.c
    # the game read its resident archives a second time and 3.3 MB ran out entering the first course
    # (Break from the heap's failure callback 0x2F0B98); with it, 3.3 MB is enough on the probe's
    # route. Kept as a margin: the resident models' buffers are now in this heap too (FCRAM).
    0x101D48: ['r1 = 0x00800000u;'],
}
PATCH_EXPECT = {0x101D48: 'ldr'}
# Lines run before an instruction (which is still translated after them): address -> (expected
# mnemonic, C lines).
PRE_PATCHES = {
    # The last Bowser area normally loads after the castle door. When entering it
    # directly for the test, allocate its resources after the world map is gone.
    0x17C9F4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_skip_map_preload(void);',
                       '  if (msr_coop_skip_map_preload()) { SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # Course preload is optional while the world map is still in memory. The heap lookup
    # below can defer it. Restore the thread's original heap before skipping the preload list.
    0x1E3198: ('nop', ['#ifdef _WIN32', 'if (!r0) { r5 = 0; goto L_001E31F4; }', '#endif']),
    0x1E3204: ('add', ['#ifdef _WIN32', 'r0 = r5 != 0;', '#endif']),
    0x17CADC: ('bl', ['#ifdef _WIN32', 'if (!r0) goto L_0017CAFC;', '#endif']),
    0x1E05F4: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_scene_subheap(Cpu*, u32, u32, u32);',
                       '  SYNC_OUT; r1 = msr_coop_scene_subheap(c, r1, r4, r5); }', '#endif']),
    # StartInfo 99 selects the late spawn in the final-flagpole test courses.
    0x1234B4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_final_start_info(u32);',
                       '  msr_coop_final_start_info(r13); }', '#endif']),
    # The post-fight launcher uses the normal course start path and sets the
    # native defeat switch after the stage's actors have been registered.
    0x123D7C: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_final_castle_active(void);',
                       '  if (msr_coop_final_castle_active()) goto L_00123DC8; }', '#endif']),
    0x123E80: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_final_castle_postfight(void);',
                       '  msr_coop_final_castle_postfight(); }', '#endif']),
    # The World 8 test enters the final castle through a World 1 course slot.
    0x257378: ('push', ['#ifdef _WIN32', '{ extern int msr_coop_final_test_ending(u32, u32);',
                       '  if (msr_coop_final_test_ending(r0, r14)) { r0 = 1; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # 2P debug build: after the normal course creates and registers its player. r4 is the actor,
    # r8 is the course allocator and sp+0x38 / sp+0x5c hold the player spawn and resource parameters.
    0x12355C: ('nop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_create(Cpu*, u32, u32, u32, u32, u32);',
                         '  SYNC_OUT; msr_coop_create(c, r4, rd32(r4 + 0x84u), r8, r13 + 0x38u, r13 + 0x5cu); }', '#endif']),
    0x17F3B4: ('nop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_hint_create(Cpu*, u32, u32, u32, u32);',
                         '  SYNC_OUT; msr_coop_hint_create(c, r5, r4, r13 + 0x78u, r13 + 0xa0u); }', '#endif']),
    0x270B00: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_spawn_position(Cpu*, u32, u32, u32); SYNC_OUT; msr_coop_spawn_position(c, r13, r4, r5); }', '#endif']),
    # Use the native suspended update for both players until the course intro releases them.
    0x132A68: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_entrance_hold(Cpu*, u32, u32);',
                       '  SYNC_OUT; r0 = msr_coop_entrance_hold(c, r4, r0); }', '#endif']),
    # The native form transition still needs its own update to finish. A paused teammate
    # skips the movement update and keeps their current action and velocity.
    0x132AF0: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_freeze_movement(u32);',
                       '  if (!r0 && msr_coop_freeze_movement(r4)) goto L_00132B88; }', '#endif']),
    0x1E7530: ('stm', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_model_capacity(u32); r5 = msr_coop_model_capacity(r5); }', '#endif']),
    # r4 is the player's input object. Substitute Luigi's Circle Pad before it is transformed.
    # It also runs pending 2P moves, which call the game with this thread's registers.
    0x13381C: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_player_stick(Cpu*, u32, u32*, u32*); SYNC_OUT; msr_coop_player_stick(c, r4, &r0, &r1); }', '#endif']),
    # The CTR pad is updated once per game input frame. Its public action queries read
    # pressed at +0 and held at +0x10C. Route those queries to pad two in its player's callbacks.
    0x1326FC: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_player_movement(Cpu*, u32); SYNC_OUT; if (msr_coop_player_movement(c, r0)) return; }', '#endif']),
    0x26E1D4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_player_two_physics(Cpu*); u32 params = msr_coop_player_two_physics(c);',
                       '  if (params) { r0 = params; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # The native resolver tries the "Luigi" prefix only when the selected brother is Luigi.
    # Base that choice on the model playing the action in co-op.
    0x26360C: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_animation_character(Cpu*, u32, u32);',
                       '  r0 = msr_coop_animation_character(c, r5, r0); }', '#endif']),
    0x263668: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_animation_playback(u32, u32);',
                       '  msr_coop_animation_playback(r5, rd32(r4 + 4)); }', '#endif']),
    0x2D9674: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_latch_second_pad_buttons(u32); msr_coop_latch_second_pad_buttons(r4); }', '#endif']),
    0x24CA8C: ('ands', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern u32 msr_coop_second_pad_buttons(Cpu*, u32, u32, int); r0 = msr_coop_second_pad_buttons(c, r4, r0, 1); }', '#endif']),
    # TreeA owns two adjacent climb states in co-op. Construct, start and step the second one
    # alongside the original, then run its transform update in TreeA's movement callback.
    0x2F9F64: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_size(u32); r0 = msr_coop_tree_size(r0); }', '#endif']),
    0x2F9F78: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_tree_construct(Cpu*, u32, u32); SYNC_OUT; msr_coop_tree_construct(c, r0, r4); }', '#endif']),
    0x2F9DC4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_tree_start(Cpu*, u32); SYNC_OUT; msr_coop_tree_start(c, rd32(r4 + 0x60u)); }', '#endif']),
    0x2F9E90: ('blx', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_tree_update(Cpu*, u32); SYNC_OUT; msr_coop_tree_update(c, r0); }', '#endif']),
    0x177B64: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_tree_position(Cpu*, u32); SYNC_OUT; msr_coop_tree_position(c, r4); }', '#endif']),
    0x250F20: ('ands', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern u32 msr_coop_second_pad_buttons(Cpu*, u32, u32, int); r0 = msr_coop_second_pad_buttons(c, r4, r0, 0); }',
                        '{ extern u32 msr_coop_tree_directions(Cpu*, u32); r0 = msr_coop_tree_directions(c, r0); }', '#endif']),
    # TreeA forwards sensor messages to its climb state. r2 is the sender's hit sensor.
    0x2F95C0: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_slot(u32, u32); r0 = msr_coop_tree_slot(r0, r7); }', '#endif']),
    0x2F9668: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_slot(u32, u32); r0 = msr_coop_tree_slot(r0, r7); }', '#endif']),
    0x177238: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_tree_reject(u32, u32, u32);',
                         '  if (msr_coop_tree_reject(r0, r1, r2)) { r0 = 0; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # TreeA's contact-speed check gets the active player. Use the sender saved in r7 instead.
    0x2F95A4: ('vldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_player(u32, u32); r0 = msr_coop_tree_player(r0, r7); }', '#endif']),
    # The general bind helper (0x2786A4) attaches player one's action controller to the object
    # that sent the message. All 21 callers (trees, note blocks, pipes and others) pass the
    # sender's hit sensor in r1 (r6 here), so bind the player who touched the object.
    0x2786B4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_bind_player(u32, u32, u32);',
                        '  r0 = msr_coop_bind_player(r0, r6, rd32(r13 + 12u)); }', '#endif']),
    # Route the telescope's stick and buttons to the viewer, leaving camera motion native.
    0x323FC0: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_telescope_reject(u32, u32, u32);',
                        '  if (msr_coop_telescope_reject(r0, r1, r2)) { r0 = 0; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x324004: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_telescope_bind(Cpu*, u32, u32);',
                       '  SYNC_OUT; msr_coop_telescope_bind(c, r4, r0); }', '#endif']),
    0x34F8C4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_telescope_update(Cpu*, u32);',
                       '  SYNC_OUT; if (msr_coop_telescope_update(c, r1)) return; }', '#endif']),
    0x15DD94: ('vldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_telescope_stick(Cpu*, u32, u32);',
                       '  r0 = msr_coop_telescope_stick(c, r0, r13); }', '#endif']),
    0x324E44: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_telescope_place_partner(Cpu*, u32, u32);',
                       '  SYNC_OUT; msr_coop_telescope_place_partner(c, r5, r1); }', '#endif']),
    0x324FB8: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_telescope_release(Cpu*, u32);',
                       '  SYNC_OUT; msr_coop_telescope_release(c, r5); }', '#endif']),
    # Note blocks (component made at 0x14891C) keep one bound player controller at +0x10.
    # A second player bound during a bounce overwrote the first, who then stayed frozen. Keep the
    # first one there and the newcomer in a second slot (coop_test.c), and repeat every call the
    # bounce state (0x1486C4) makes on the slot for the second slot: launch on the first step and
    # on a button press (0x1482D0), follow the block (0x2698A4), jump (0x265EDC), release.
    0x147DDC: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_bind_begin(u32); msr_coop_note_bind_begin(r4); }', '#endif']),
    0x147E0C: ('b', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_bind_end(u32); msr_coop_note_bind_end(r4); }', '#endif']),
    0x1487B8: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_mirror(Cpu*, u32, int); SYNC_OUT; msr_coop_note_mirror(c, r4, 0); }', '#endif']),
    0x14881C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_mirror(Cpu*, u32, int); SYNC_OUT; msr_coop_note_mirror(c, r4, 1); }', '#endif']),
    0x148884: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_mirror(Cpu*, u32, int); SYNC_OUT; msr_coop_note_mirror(c, r4, 0); }', '#endif']),
    0x148898: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_mirror(Cpu*, u32, int); SYNC_OUT; msr_coop_note_mirror(c, r4, 2); }', '#endif']),
    0x1488B4: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_mirror(Cpu*, u32, int); SYNC_OUT; msr_coop_note_mirror(c, r4, 3); }', '#endif']),
    0x1482F8: ('cmp', ['#ifdef __SWITCH__',
                       '{ extern u32 msr_coop_switch_note_jump(u32, u32); r0 = msr_coop_switch_note_jump(r4, r0); }', '#endif']),
    # Rainbow blocks use a separate controller once the launch starts.
    **{site: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern int msr_coop_rainbow_busy(u32, u32, u32);',
                        '  if (msr_coop_rainbow_busy(r0, r1, r2)) { r0 = r1 != 0x38u; SYNC_OUT; c->pc = r14; return; } }', '#endif'])
       for site in (0x146FF0, 0x145528)},
    0x14726C: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', 'r5 = r1;', '#endif']),
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)',
                    '{ extern void msr_coop_rainbow_bind(Cpu*, u32, u32, u32, int);',
                    f'  SYNC_OUT; msr_coop_rainbow_bind(c, r4, {controller}, {receiver}, {launch}); }}', '#endif'])
       for site, op, controller, receiver, launch in (
           (0x14727C, 'str', 'r1', 'r5', 1), (0x145574, 'vldr', 'r0', 'r7', 0))},
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)',
                    '{ extern void msr_coop_rainbow_mirror(Cpu*, u32, u32);',
                    f'  {guard} SYNC_OUT; msr_coop_rainbow_mirror(c, r4, 0x{method:X}u); {close} }}', '#endif'])
       for site, op, method, guard, close in (
           (0x1470D0, 'bl', 0x26AAD4, '', ''),
           (0x147108, 'bl', 0x273000, '', ''),
           (0x147170, 'bl', 0x26A930, '', ''),
           (0x147204, 'bl', 0x2698A4, '', ''),
           (0x147210, 'bl', 0x26AA80, '', ''),
           (0x14722C, 'bl', 0x27303C, '', ''),
           (0x1472DC, 'bl', 0x273048, '', ''),
           (0x1472F8, 'bl', 0x27303C, '', ''),
           (0x147310, 'bl', 0x2695A4, '', ''),
           (0x1474F8, 'bl', 0x273048, '', ''),
           (0x14751C, 'bl', 0x273000, '', ''),
           (0x147528, 'blne', 0x26A930, 'if (!Z) {', '}'),
           (0x145590, 'bl', 0x273048, '', ''),
           (0x1455AC, 'bl', 0x27303C, '', ''),
           (0x1455C4, 'bl', 0x2698A4, '', ''),
           (0x1455DC, 'bl', 0x26AA80, '', ''),
           (0x145640, 'bl', 0x273000, '', ''),
           (0x145668, 'bl', 0x26AAD4, '', ''))},
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)',
                    '{ extern void msr_coop_rainbow_finish(u32); msr_coop_rainbow_finish(r4); }', '#endif'])
       for site, op in ((0x14710C, 'ldr'), (0x1475AC, 'bl'), (0x145690, 'ldr'))},
    **{site: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_rainbow_subject(u32, u32);',
                       f'  if (rd32(r13 + 4u) == 0x{caller:X}u) r0 = msr_coop_rainbow_subject(r4, r0); }}', '#endif'])
       for site, caller in ((0x2786F4, 0x147548), (0x2660DC, 0x147558))},
    # Ground-contact checks must use the sensor sender.
    0x27A5CC: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_trample_subject(u32, u32);',
                       '  u32 caller = rd32(r13 + 4u);',
                       '  if (caller == 0x12E4E0u || caller == 0x147F38u) r0 = msr_coop_trample_subject(r0, r6);',
                       '  if (caller == 0x14277Cu) { extern u32 msr_coop_koopa_camera_subject(u32); r0 = msr_coop_koopa_camera_subject(r0); }',
                       '  if (caller == 0x217318u) { extern u32 msr_coop_spotlight_subject(u32); r0 = msr_coop_spotlight_subject(r0); } }',
                       '#endif']),
    # KoopaSwitch and KoopaSwitchLast share this handler.
    0x12E4B4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern int msr_coop_koopa_switch_busy(u32, u32, u32);',
                        '  if (msr_coop_koopa_switch_busy(r0, r1, r2)) { r0 = r1 != 0x38u; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x12E578: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_koopa_switch_bound(u32, u32); msr_coop_koopa_switch_bound(r4, r0); }', '#endif']),
    # A boss defeat can finish off-camera in co-op. The area lookup returns
    # zero when neither player is in one of the native camera volumes.
    0x142720: ('ldr', ['if (!r0) goto L_00142764;']),
    0x1427CC: ('ldr', ['if (!r0) goto L_001427D8;']),
    # Bounce mushrooms keep their native compression, and run the rider launch
    # subrange for each controller before resetting the animation state.
    0x12734C: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_trampoline_bind(u32, u32);',
                       '  if (msr_coop_trampoline_bind(r4, r0)) goto L_00127388; }', '#endif']),
    0x127598: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_trampoline_jump(u32, u32);',
                       '  u32 high = rd32(r4 + 0x7Cu); wr32(r13 + 0x5Cu, high); msr_coop_trampoline_jump(r4, high); }', '#endif']),
    0x1276D0: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_trampoline_next(u32); extern void msr_coop_trampoline_jump(u32, u32);',
                       '  if (msr_coop_trampoline_next(r4)) { msr_coop_trampoline_jump(r4, rd32(r13 + 0x5Cu)); goto L_001275B0; } }', '#endif']),
    # JumpFlipBoard and the jump-driven platforms in the same courses share a
    # jump predicate. Accept either player's event in both their idle and moving states.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                          '{ extern u32 msr_coop_flip_jump(Cpu*, u32); SYNC_OUT;',
                          '  r0 = msr_coop_flip_jump(c, r0); }', '#endif'])
       for address in (0x311084, 0x34B4FC, 0x34B5DC, 0x34B730, 0x35B274, 0x35B33C)},
    # Pipes check that the player asking to enter stands upright on them (0x2F571C) with the
    # player-one helper 0x27863C. The pipe's message handler keeps the sender's sensor in r6.
    0x278648: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_player(u32, u32);',
                        '  if (rd32(r13 + 4u) == 0x2f5720u) r0 = msr_coop_tree_player(r0, r6); }', '#endif']),
    # TrampleSwitch checks the downward velocity and foot sensor of the rider.
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)',
                   '{ extern u32 msr_coop_trample_subject(u32, u32);',
                   f'  if (rd32(r13 + {stack}u) == 0x{return_pc:X}u) r0 = msr_coop_trample_subject(r0, {sender}); }}',
                   '#endif'])
       for site, op, stack, return_pc, sender in (
           (0x2D1954, 'bl', 4, 0x14522C, 'r5'), (0x277BFC, 'cmp', 12, 0x145248, 'r4'))},
    0x14525C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_trample_activated(u32); msr_coop_trample_activated(r5); }', '#endif']),
    # The last note immediately calls its generator. Keep the collecting sensor
    # in the note's saved r6 and use it for the generator's reward position query.
    0x3125C0: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', 'r6 = r2;', '#endif']),
    0x2592FC: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern u32 msr_coop_note_reward_subject(u32, u32);',
                        '  if (rd32(r13 + 4u) == 0x1711D4u) r0 = msr_coop_note_reward_subject(r0, r6); }', '#endif']),
    # BoomerangMountainBalancePassage normally replaces its tilt target on every
    # ground message. Save one target per rider until the next physics step.
    0x396FBC: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', 'r0 += 0x1Cu;', '#endif']),
    0x1559A4: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', 'wr32(r0 + 0xB8u, 0);', '#endif']),
    0x155438: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', 'wr32(r13 + 0x44u, r5);', '#endif']),
    0x1555B0: ('stm', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_seesaw_contact(u32, u32, u32);',
                       '  msr_coop_seesaw_contact(r4 - 0x70u, rd32(r13 + 0x44u), r3); }', '#endif']),
    0x1556B4: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_seesaw_weight(u32); msr_coop_seesaw_weight(r4); }', '#endif']),
    # BalanceTruck keeps both ground contacts next to the native actor's fields.
    0x3966E4: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', 'r0 += 0x68u;', '#endif']),
    0x135498: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', 'wr32(r0 + 0xB4u, 0);', '#endif']),
    0x13427C: ('vldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern int msr_coop_truck_press(u32, u32, float); SYNC_OUT;',
                        '  if (msr_coop_truck_press(r4, r6, sf(c, 0))) goto L_001342BC; }', '#endif']),
    0x26D6B8: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_coop_truck_weight(u32); msr_coop_truck_weight(r0); }', '#endif']),
    **{address: ('vldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                          '{ extern void msr_coop_truck_lights(Cpu*, u32); SYNC_OUT; msr_coop_truck_lights(c, r4); }', '#endif'])
       for address in (0x1343B8, 0x134E44, 0x1351CC)},
    # Brick attacks check whether the player is Small. The brick's message keeps the actual
    # attacking sensor in r7, so use its owner's form for both native break paths.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_brick_is_small(u32, u32);',
                         '  r0 = msr_coop_brick_is_small(r0, r7); }', '#endif'])
       for address in (0x117E0C, 0x117EE0)},
    # Preserve the entrance's native readiness checks while the other player has time to join.
    **{address: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_portal_reject(u32, u32, u32);',
                           '  if (msr_coop_portal_reject(r0, r1, r2)) { r0 = 0; SYNC_OUT; c->pc = r14; return; }',
                           *(['  extern int msr_coop_portal_probe(u32, u32, u32);',
                              '  if (msr_coop_portal_probe(r0, r1, r2)) { r0 = 1; SYNC_OUT; c->pc = r14; return; }']
                             if address == 0x318C58 else []), '}', '#endif'])
       for address in (0x2F5668, 0x318C58, 0x14A870)},
    # The pipe has checked that the player is crouching or moving into its mouth. Allow the bind
    # while its entry state is running for the other player.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_portal_probe(u32, u32, u32);',
                          '  if (msr_coop_portal_probe(r4, r5, r6)) r0 = 1; }', '#endif'])
       for address in (0x2F583C, 0x14A90C)},
    **{site: ('cmp', ['#ifdef __SWITCH__', '{ extern u32 msr_coop_pipe_crouch(u32, u32);',
                      '  r0 = msr_coop_pipe_crouch(r6, r0); }', '#endif'])
       for site in (0x14A8F4, 0x2F5824)},
    0x1DA06C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_coop_pipe_exits(Cpu*); SYNC_OUT; msr_coop_pipe_exits(c); }', '#endif']),
    0x1C2B4C: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       'if (!r0) { extern u32 msr_coop_view_area(Cpu*, u32); SYNC_OUT;',
                       '  r0 = msr_coop_view_area(c, r6); }', '#endif']),
    **{site: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern int msr_coop_keep_actor_active(u32);',
                      f'  if (r0 && msr_coop_keep_actor_active({clipping})) r0 = 0; }}', '#endif'])
       for site, clipping in ((0x1D4064, 'r4'), (0x1DC3A8, 'rd32(rd32(r4 + 8u) + 4u * r5)'))},
    **{address: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_portal_touch(Cpu*, u32, u32, u32, int); SYNC_OUT;',
                         f'  if (msr_coop_portal_touch(c, r4, r6, r7, {kind})) goto L_{accept:08X}; }}', '#endif'])
       for address, kind, accept in ((0x2F5864, 0, 0x2F5914), (0x318CF4, 1, 0x318D34),
                                     (0x14A934, 2, 0x14A95C))},
    # Hold the players inside after the entry, before the native transition to the exit.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_portal_entry_done(Cpu*, u32, u32); SYNC_OUT;',
                          '  r0 = msr_coop_portal_entry_done(c, r0, r4); }', '#endif'])
       for address in (0x3454A0, 0x3191C4, 0x34DD28, 0x34CF70, 0x35C78C)},
    # GyroLauncher uses the pipe's bind messages and plays DokanIn before aiming.
    0x13A478: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_cannon_contact(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       '  int accepted = msr_coop_cannon_contact(c, r0, r1, r2, r3);',
                       '  if (accepted >= 0) { c->r[0] = accepted; c->pc = r14; return; } }', '#endif']),
    0x13A53C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern int msr_coop_cannon_begin(Cpu*, u32, u32, u32); SYNC_OUT;',
                      '  if (msr_coop_cannon_begin(c, r4, r6, r7)) goto L_0013A540; }', '#endif']),
    0x35902C: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_cannon_entry_done(Cpu*, u32, u32); SYNC_OUT;',
                       '  r0 = msr_coop_cannon_entry_done(c, r0, r4); }', '#endif']),
    # These calls operate on the rider, while the cannon, camera and sound transitions run once.
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                     '{ extern void msr_coop_cannon_call(Cpu*, u32, u32, u32, u32, int); SYNC_OUT;',
                     f'  msr_coop_cannon_call(c, r4, r0, r1, 0x{fn:X}u, {int(fn in (0x273000, 0x26F9A8))}); }}', '#endif'])
       for site, fn in (
           (0x13B794, 0x2CE7E4), (0x13B7A0, 0x26AA80), (0x13B7D0, 0x2698A4), (0x13B7F8, 0x273048),
           (0x13B830, 0x27303C), (0x13B844, 0x27303C), (0x13A820, 0x2695B0), (0x13A850, 0x2695A4),
           (0x13A858, 0x269598), (0x13B2A8, 0x273048), (0x13B2B4, 0x26A930), (0x13B338, 0x27303C),
           (0x13B388, 0x26AA80), (0x13B3BC, 0x26AA80), (0x13A98C, 0x26AA80), (0x13A9A4, 0x27303C),
           (0x13A9B0, 0x273048), (0x13A9EC, 0x26FAF4), (0x13A674, 0x26AA80), (0x13A690, 0x27303C),
           (0x13A744, 0x273048), (0x13A750, 0x26AA74), (0x13A75C, 0x273000), (0x13AA4C, 0x27303C),
           (0x13AA58, 0x26AA74), (0x13AA64, 0x273000), (0x13AAE0, 0x27303C), (0x13AAEC, 0x26AA74),
           (0x13AAF8, 0x273000), (0x13B928, 0x26AA80), (0x13B944, 0x27303C), (0x13B950, 0x273000),
           (0x359160, 0x26FAF4), (0x35916C, 0x273000), (0x3591CC, 0x27303C), (0x3591D4, 0x26FAF4),
           (0x3591E0, 0x2CF0C4), (0x359214, 0x26F9A8))},
    # Linked WarpDoors in courses and the one-way WarpDoorKinopio used for a house's goal.
    **{address: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                           '{ extern int msr_coop_door_contact(Cpu*, u32, u32, u32, u32, int); SYNC_OUT;',
                           f'  int accepted = msr_coop_door_contact(c, r0, r1, r2, r3, {goal_door});',
                           '  if (accepted >= 0) { c->r[0] = accepted; c->pc = r14; return; } }', '#endif'])
       for address, goal_door in ((0x319474, 0), (0x315728, 1))},
    **{address: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                         '{ extern int msr_coop_door_begin(Cpu*, u32, u32, u32, int); SYNC_OUT;',
                         f'  if (msr_coop_door_begin(c, r4, {sender}, r7, {goal_door})) goto L_{address + 4:08X}; }}', '#endif'])
       for address, sender, goal_door in ((0x319510, 'r5', 0), (0x3157B4, 'r6', 1))},
    # Repeat the native WarpDoor exit sequence after the lead player has stepped out.
    0x319A60: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_door_keep_exit_camera(u32);',
                       '  if (msr_coop_door_keep_exit_camera(r4)) goto L_00319A88; }', '#endif']),
    0x34DDA4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_door_exit_wait(Cpu*, u32); SYNC_OUT;',
                       '  if (msr_coop_door_exit_wait(c, r4)) goto L_0034DE44; }', '#endif']),
    0x34DDDC: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern void msr_coop_door_exit_offset(Cpu*, u32); SYNC_OUT;',
                      '  msr_coop_door_exit_offset(c, r4); }', '#endif']),
    0x34DDE8: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern int msr_coop_door_exit_released(Cpu*, u32); SYNC_OUT;',
                      '  if (msr_coop_door_exit_released(c, r4)) goto L_0034DE44; }', '#endif']),
    0x17F764: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_house_exit_area(Cpu*, u32); SYNC_OUT;',
                       '  r0 = msr_coop_house_exit_area(c, r0); }', '#endif']),
    0x31906C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_warp_show_entry(u32);',
                       '  if (msr_coop_warp_show_entry(r4)) goto L_00319070; }', '#endif']),
    # WarpPorter has its own entry, wipe, and ten-second room countdown.
    0x127C7C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_mystery_contact(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       '  int accepted = msr_coop_mystery_contact(c, r0, r1, r2, r3);',
                       '  if (accepted >= 0) { c->r[0] = accepted; c->pc = r14; return; } }', '#endif']),
    0x127CE0: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_mystery_begin(Cpu*, u32, u32, u32); SYNC_OUT;',
                       '  msr_coop_mystery_begin(c, r4, r6, r7); }', '#endif']),
    0x354B0C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_mystery_delay_wipe(u32);',
                       '  if (msr_coop_mystery_delay_wipe(r4)) goto L_00354B10; }', '#endif']),
    0x354B18: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_mystery_entry_done(Cpu*, u32, u32); SYNC_OUT;',
                       '  r0 = msr_coop_mystery_entry_done(c, r0, r4); }', '#endif']),
    **{address: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_coop_mystery_move(Cpu*, u32, u32, u32, int); SYNC_OUT;',
                        f'  msr_coop_mystery_move(c, r4, r0, r1, {entering}); }}', '#endif'])
       for address, entering in ((0x3549D8, 1), (0x3548E8, 0))},
    0x354748: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_mystery_room_release(Cpu*, u32);',
                       '  SYNC_OUT; msr_coop_mystery_room_release(c, r0); }', '#endif']),
    **{address: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_portal_mirror(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       f'  msr_coop_portal_mirror(c, r0, r1, r14, 0x{address:X}u); }}', '#endif'])
       for address, op in ((0x273048, 'ldr'), (0x2695B0, 'ldr'), (0x2179B8, 'ldr'), (0x2697F4, 'ldr'),
                           (0x2CF114, 'ldr'), (0x21E758, 'ldr'), (0x273000, 'push'), (0x26F9A8, 'push'))},
    # A dead player keeps its native death animation without processing sensor hits.
    0x1302C4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_ignore_dead_contact(Cpu*, u32); SYNC_OUT;',
                       '  if (msr_coop_ignore_dead_contact(c, r0)) { c->r[0] = 0; c->pc = r14; return; } }', '#endif']),
    0x130430: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_ignore_dead_contact(Cpu*, u32); SYNC_OUT;',
                       '  if (msr_coop_ignore_dead_contact(c, r0)) { c->pc = r14; return; } }', '#endif']),
    # Each player's star expires independently. Only stop the shared cue when both have timed out.
    0x19F860: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_star_started(u32); msr_coop_star_started(r4); }', '#endif']),
    **{address: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_star_keep_music(u32);',
                         f'  if (msr_coop_star_keep_music(r4)) goto L_{address + 4:08X}; }}', '#endif'])
       for address in (0x19F6B0, 0x19F7BC)},
    # 2P: the lives icon, blank in co-op (coop_test.c msr_coop_lives_icon; r2 the head glyph of 0x26C3CC).
    0x26C3F4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_lives_icon(u32); r2 = msr_coop_lives_icon(r2); }', '#endif']),
    # 2P: a checkpoint flag shows the emblem of the player who reached it (coop_test.c).
    0x3530B4: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_checkpoint_luigi(u32, u32, int); r0 = msr_coop_checkpoint_luigi(r4, r0, 1); }', '#endif']),
    0x121DE8: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_checkpoint_luigi(u32, u32, int); r0 = msr_coop_checkpoint_luigi(r4, r0, 0); }', '#endif']),
    # CoinRedStarter shares its red coin count, and gives each living player their own power-up.
    0x149488: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_red_ring_reward(u32, int); r0 = msr_coop_red_ring_reward(r0, 0); }', '#endif']),
    0x14958C: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_red_ring_reward(u32, int); r0 = msr_coop_red_ring_reward(r0, 1); }', '#endif']),
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_red_ring_spawn(Cpu*, u32, u32, u32); SYNC_OUT;',
                     f'  if (msr_coop_red_ring_spawn(c, r0, r2, 0x{fn:X}u)) goto L_{site + 4:08X}; }}', '#endif'])
       for site, fn in ((0x1494E0, 0x265910), (0x149520, 0x2658D0), (0x149560, 0x265890))},
    0x149718: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_red_ring_activated(u32, u32); msr_coop_red_ring_activated(r5, r4); }', '#endif']),
    # Measure incoming stock against the free or lower-ranked slot, and keep the
    # native reserve sound and animation when slot two is the destination.
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_reserve_compare(u32, u32);',
                    f'  r0 = msr_coop_reserve_compare(r0, {item}); }}', '#endif'])
       for site, op, item in ((0x225A10, 'ldr', 'r5'), (0x18AA4C, 'ldr', 'r4'))},
    0x255CB0: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_reserve_store(u32);',
                       '  if (msr_coop_reserve_store(r0)) goto L_00255CB4; }', '#endif']),
    # Route only the native reserve placement queries to the controller's player.
    0x18AB5C: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_reserve_choose_recipient(Cpu*, u32);',
                       '  SYNC_OUT; if (!msr_coop_reserve_choose_recipient(c, r0)) goto L_0018AC60; }', '#endif']),
    0x18ABF0: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_finish_placement(u32, u32);',
                       '  msr_coop_reserve_finish_placement(r13 + 0x30u, r4); }', '#endif']),
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_reserve_consume(void);',
                     '  r0 = msr_coop_reserve_consume(); }', '#endif'])
       for site in (0x18AB6C, 0x368F74)},
    0x25AEC8: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_reserve_begin(u32, u32);',
                       '  r0 = msr_coop_reserve_begin(r5, r0); }', '#endif']),
    **{site: ('strb', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_save(u32);',
                       f'  msr_coop_reserve_save({record}); }}', '#endif'])
       for site, record in ((0x16B3C8, 'r6'), (0x16B4B0, 'r6'), (0x16BD18, 'r8'))},
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_on_miss(u32);',
                    '  msr_coop_reserve_on_miss(r0); }', '#endif'])
       for site, op in ((0x16BC98, 'mov'), (0x16BDF4, 'cmp'))},
    # The extra native HUD models use the same six objects and the same ItemStock camera.
    0x158A94: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_reserve_models(void);',
                       '  if (msr_coop_reserve_models()) r0 = 0x30; }', '#endif']),
    0x158AB4: ('ldrne', ['#if defined(_WIN32) || defined(__SWITCH__)',
                          'if (r4 >= 6u) { if (!Z) r1 = rd32(r9 + 4u * (r4 - 6u)); goto L_00158AB8; }', '#endif']),
    0x158ACC: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', 'if (r4 >= 6u) r0 -= 6u;', '#endif']),
    0x158B08: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_reserve_models(void);',
                        '  if (r4 >= 6u && r4 < 12u && msr_coop_reserve_models()) goto L_00158AA8; }', '#endif']),
    0x158B28: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_hud_init(u32);',
                      '  msr_coop_reserve_hud_init(r5); }', '#endif']),
    **{site: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_hud_update(Cpu*, u32);',
                    '  SYNC_OUT; msr_coop_reserve_hud_update(c, r4); }', '#endif'])
       for site, op in ((0x35E62C, 'mov'), (0x35E738, 'ldrb'))},
    0x35E8AC: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_reserve_refresh(Cpu*, u32);',
                        '  SYNC_OUT; if (msr_coop_reserve_refresh(c, r4)) goto L_0035E8E8; }', '#endif']),
    # 2P: the item reserve asks about the player picking the power-up up (r5 the sender), not player one.
    0x11A134: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(r5); }', '#endif']),
    0x11A138: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(0); }', '#endif']),
    0x12D69C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(r5); }', '#endif']),
    0x12D6A0: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(0); }', '#endif']),
    0x1579A8: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(r5); }', '#endif']),
    0x1579AC: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(0); }', '#endif']),
    0x323504: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(r5); }', '#endif']),
    0x323508: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(0); }', '#endif']),
    0x176FD8: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(r5); }', '#endif']),
    0x176FDC: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_collector(u32); msr_coop_item_collector(0); }', '#endif']),
    # The box birth calls share the typed item dispatch. The roulette holder has separate
    # direct birth functions for the preview it stopped on, with and without a launch.
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_item_box_drop(Cpu*, u32, int, u32); SYNC_OUT;',
                     f'  if (msr_coop_item_box_drop(c, 0x{birth:X}u, {holder}, 0x{mushroom:X}u)) goto L_{site + 4:08X}; }}', '#endif'])
       for site, birth, holder, mushroom in (
           # Question blocks (including long and flying blocks) and breakable item boxes.
           (0x146C30, 0x2D0578, 0, 0), (0x146CD0, 0x266318, 0, 0), (0x146D18, 0x2CDE9C, 0, 0),
           (0x1A89F8, 0x266318, 0, 0), (0x34C938, 0x266318, 0, 0),
           # Toad House presents and breakable flowerpots with an authored item.
           (0x1212C4, 0x2CFD60, 0, 0), (0x346F14, 0x266318, 0, 0),
           # Roulette: Super Star, Super Mushroom, Super Leaf, Fire Flower, Boomerang Flower.
           (0x186E68, 0x25ABE0, 1, 0), (0x186EAC, 0x2CF4E4, 1, 0),
           (0x186EFC, 0x2CF880, 1, 0), (0x186F40, 0x26BF38, 1, 0),
           (0x186F90, 0x265910, 1, 0x2CF880), (0x186FD4, 0x26BEBC, 1, 0x26BF38),
           (0x187024, 0x2658D0, 1, 0x2CF880), (0x187068, 0x279174, 1, 0x26BF38),
           (0x1870C4, 0x265890, 1, 0x2CF880), (0x187108, 0x2D0D8C, 1, 0x26BF38))},
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_box_register(Cpu*, u32, u32, u32);',
                     '  SYNC_OUT; msr_coop_item_box_register(c, r0, r1, r2); }', '#endif'])
       for site in (0x12168C, 0x1A8C34, 0x266230, 0x2D1270)},
    0x187608: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_box_register(Cpu*, u32, u32, u32);',
                     '  SYNC_OUT; msr_coop_item_box_register(c, r7, r5, ~0u); }', '#endif']),
    0x27F2C0: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_item_box_form(u32); r0 = msr_coop_item_box_form(r0); }', '#endif']),
    0x11C138: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_assist_capacity(Cpu*, u32, u32); SYNC_OUT;',
                      '  r7 = msr_coop_assist_capacity(c, r6, r7); }', '#endif']),
    0x2805B0: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_item_spawned(u32); msr_coop_item_spawned(r0); }', '#endif']),
    # PropellerBlock is created either by placement or as a question block's hidden pickup.
    **{address: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_propeller_size(u32);',
                        '  r0 = msr_coop_propeller_size(r0); }', '#endif'])
       for address in (0x396EDC, 0x2689A4)},
    **{address: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_propeller_construct(Cpu*, u32, u32);',
                      f'  SYNC_OUT; msr_coop_propeller_construct(c, r0, r13{offset}); }}', '#endif'])
       for address, op, offset in ((0x396EF8, 'add', ''), (0x2689C8, 'str', ' + 0x10u'))},
    0x152A6C: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_propeller_init(Cpu*, u32, u32);',
                        '  SYNC_OUT; msr_coop_propeller_init(c, r4, r5); }', '#endif']),
    0x152ACC: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_propeller_appear(Cpu*, u32);',
                        '  SYNC_OUT; msr_coop_propeller_appear(c, r0); }', '#endif']),
    0x1528C0: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_propeller_collected(u32, u32);',
                        '  msr_coop_propeller_collected(r4, r5); }', '#endif']),
    # 2P: a tightrope has one rider and one sensor position. Make a second native Rope in the
    # factory allocation, initialize it from the same stage entry, and hide it and skip its posts.
    0x397F64: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_rope_size(u32); r0 = msr_coop_rope_size(r0); }', '#endif']),
    0x397F80: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_rope_construct(Cpu*, u32, u32); SYNC_OUT; msr_coop_rope_construct(c, r0, r13); }', '#endif']),
    **{address: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_rope_init(Cpu*, u32, u32); SYNC_OUT; msr_coop_rope_init(c, r4, r7); }', '#endif'])
       for address in (0x2D91FC, 0x2D9210)},
    0x2D9128: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_rope_skip_posts(u32); if (msr_coop_rope_skip_posts(r4)) goto L_002D912C; }', '#endif']),
    0x2D91A8: ('vstr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_rope_hidden(u32); if (msr_coop_rope_hidden(r4)) goto L_002D9200; }', '#endif']),
    0x2D8DCC: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_rope_model(Cpu*, u32); SYNC_OUT; msr_coop_rope_model(c, r4); }', '#endif']),
    # Each Rope moves its bind sensor toward its player and only accepts that player's messages.
    # The landing check (0x2D85C8) and bind (0x2D9268) also need the sender's velocity (0x2D1948).
    0x2D8570: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_rope_ignore(u32, u32); if (msr_coop_rope_ignore(r0, r2)) { r0 = 0; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x26DF14: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_rope_player_pos(u32, u32); r0 = msr_coop_rope_player_pos(r0, r4); }', '#endif']),
    0x2D1954: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_rope_toucher(u32, u32, u32, u32); r0 = msr_coop_rope_toucher(r0, rd32(r13 + 4u), r7, r4); }', '#endif']),
    # 2P: intercept a confirmed goal-pole grab and defer the clear sequence until the other player
    # grabs it or the grace period ends. Keep the pole's bind sensor by the eligible player.
    0x316780: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_goal_reject(u32, u32, u32);',
                         '  if (msr_coop_goal_reject(r0, r1, r2)) { r0 = 0; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x3168F0: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_goal_touch(Cpu*, u32, u32, u32); SYNC_OUT;',
                        '  if (msr_coop_goal_touch(c, r4, r6, r7)) goto L_0031697C; }', '#endif']),
    0x317E00: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_goal_frame(Cpu*, u32); SYNC_OUT; msr_coop_goal_frame(c, r0); }', '#endif']),
    0x317ECC: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_probe_position(u32, u32); r0 = msr_coop_goal_probe_position(r0, r4); }', '#endif']),
    0x317EE4: ('vldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_probe_position(u32, u32); r0 = msr_coop_goal_probe_position(r0, r4); }', '#endif']),
    0x317054: ('vsub.f32', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern float msr_coop_goal_flag_height(u32, float);',
                           '  set_sf(c, 0, msr_coop_goal_flag_height(r4, sf(c, 0))); }', '#endif']),
    0x34D60C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_top_controller(u32, u32);',
                        '  r0 = msr_coop_goal_top_controller(r4, r0); }', '#endif']),
    # The pole's flag emblem and the character-clear switches are independent of the save's lead.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_flag_color(u32, u32); r0 = msr_coop_goal_flag_color(r0, r4); }', '#endif'])
       for address in (0x31FA8C, 0x31FD20)},
    0x16B590: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_credit(Cpu*, u32, u32, u32); SYNC_OUT;',
                        '  r2 = msr_coop_goal_credit(c, r0, r1, r2); }', '#endif']),
    **{address: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_goal_map_flag(Cpu*, u32, int); SYNC_OUT;',
                         '  u32 flag = msr_coop_goal_map_flag(c, r4, (int)r5); if (flag) { r0 = flag; goto L_0025B0D0; } }', '#endif'])
       for address in (0x25B0CC, 0x25B0D4, 0x25B0E4, 0x25B0EC)},
    # Mirror the goal sequence's rider-only animation and facing calls for the other controller.
    0x31744C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_goal_mirror(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       '  msr_coop_goal_mirror(c, r0, r1, 0x317450u, 0x273098u); }', '#endif']),
    **{address: (op, ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_goal_mirror(Cpu*, u32, u32, u32, u32);',
                       '  extern void msr_coop_portal_mirror(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       f'  msr_coop_goal_mirror(c, r0, r1, r14, 0x{address:X}u);',
                       f'  msr_coop_portal_mirror(c, r0, r1, r14, 0x{address:X}u); }}', '#endif'])
       for address, op in ((0x27303C, 'ldr'), (0x2695A4, 'ldr'), (0x26AA80, 'push'))},
    # The native pause layouts open and close while the scheduler keeps running.
    **{site: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_catch_up_pause(int);',
                       f'  msr_coop_catch_up_pause({paused}); }}', '#endif'])
       for site, paused in ((0x3214BC, 1), (0x321490, 0), (0x13DC60, 1), (0x13DC34, 0))},
    # After the credits, use the game's path that continues without the Luigi letter.
    0x3693F0: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_skip_luigi_letter(u32);',
                       '  r0 = msr_coop_skip_luigi_letter(r0); }', '#endif']),
    # Special 1 castle: use the replay path for the prison scene and its
    # in-course rescue actors, then bypass the post-clear rescue movie.
    0x36D5DC: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_prison_intro(u32); r0 = msr_coop_prison_intro(r0); }', '#endif']),
    0x2F8938: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_prison_luigi(u32); r0 = msr_coop_prison_luigi(r0); }', '#endif']),
    **{site: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_prison_goal(u32); r0 = msr_coop_prison_goal(r0); }', '#endif'])
       for site in (0x31739C, 0x3175A8, 0x317764)},
    0x1B5A44: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_rescue_outro(void);',
                       '  if (msr_coop_rescue_outro()) goto L_001B5A5C; }', '#endif']),
    # Mirror the loading wipe's player-specific line only where one is authored.
    **{site: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_wipe_voice(Cpu*, u32);',
                     f'  SYNC_OUT; msr_coop_wipe_voice(c, 0x{other:X}u); }}', '#endif'])
       for site, other in ((0x1830DC, 0x183200), (0x1830FC, 0x1831D8),
                           (0x183134, 0x183270), (0x183258, 0x183228))},
    # Hold Luigi's pose during Mario's letter jump in the opening and world-unlock scenes.
    **{site: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_letter_frame(Cpu*, u32);',
                      '  SYNC_OUT; msr_coop_letter_frame(c, r4); }', '#endif'])
       for site in (0x361F2C, 0x36FD88)},
    0x15A9D0: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_demo_init(Cpu*, u32); SYNC_OUT; if (msr_coop_demo_init(c, r0)) { c->pc = r14; return; } }', '#endif']),
    0x15AD34: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_demo_call(Cpu*, u32, u32); SYNC_OUT; msr_coop_demo_call(c, r0, 0x15AD34u); }', '#endif']),
    0x15A86C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_demo_call(Cpu*, u32, u32); SYNC_OUT; msr_coop_demo_call(c, r0, 0x15A86Cu); }', '#endif']),
    0x15AD00: ('ldrb', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_demo_call(Cpu*, u32, u32); SYNC_OUT; msr_coop_demo_call(c, r0, 0x15AD00u); }', '#endif']),
    0x15ABF4: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_credits_animation_table(u32, u32);',
                       '  r5 = msr_coop_credits_animation_table(r4, r5); }', '#endif']),
    0x140C10: ('add', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_credits_frame(Cpu*, u32); SYNC_OUT;',
                        '  msr_coop_credits_frame(c, r4); }', '#endif']),
    0x361A38: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_credits_transform(Cpu*, u32, u32);',
                        '  SYNC_OUT; msr_coop_credits_transform(c, r0, r1); }', '#endif']),
    0x361A10: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_credits_sprint(Cpu*, u32);',
                         '  SYNC_OUT; msr_coop_credits_sprint(c, r4); }', '#endif']),
    0x140B64: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_credits_depart(u32);',
                        '  msr_coop_credits_depart(r0); }', '#endif']),
    0x277CE4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_brother_override; if (msr_coop_brother_override >= 0) { r0 = (u32)msr_coop_brother_override; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # Allow the map's character button in co-op without changing the native unlock flag.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                         '{ extern int msr_coop_map_can_swap(int); r0 = msr_coop_map_can_swap(r0); }', '#endif'])
       for address in (0x17C010, 0x17C258, 0x17C5D8, 0x32B2F8)},
    0x277D0C: ('b', ['#if defined(_WIN32) || defined(__SWITCH__)',
                     '{ extern int msr_coop_solo_uses_mario(Cpu*, u32); SYNC_OUT;',
                     '  if (msr_coop_solo_uses_mario(c, r0)) { r0 = 0; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # 2P: player two's power-up kept like player one's (coop_test.c "Player two's power-up"): the
    # course status's form (course end, miss, cleared), the save record's (set, reset), and his
    # start form in a course (0x27381C, as player one's is given).
    0x257368: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_event(Cpu*, int, u32); SYNC_OUT; msr_coop_form_event(c, 0, 0); }', '#endif']),
    0x176B90: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_event(Cpu*, int, u32); SYNC_OUT; msr_coop_form_event(c, 1, 0); }', '#endif']),
    0x25B608: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_event(Cpu*, int, u32);',
                        '  extern void msr_coop_reserve_reset(u32); msr_coop_reserve_reset(r0);',
                        '  SYNC_OUT; msr_coop_form_event(c, 2, 0); }', '#endif']),
    0x14AF88: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_file_event(unsigned, unsigned);',
                       '  msr_coop_reserve_file_event(r0, ~0u); }', '#endif']),
    0x14B004: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_reserve_file_event(unsigned, unsigned);',
                       '  msr_coop_reserve_file_event(r2, r1); }', '#endif']),
    0x25B390: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_event(Cpu*, int, u32); SYNC_OUT; msr_coop_form_event(c, 3, r0); }', '#endif']),
    0x25B5C8: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_event(Cpu*, int, u32); SYNC_OUT; msr_coop_form_event(c, 4, r0); }', '#endif']),
    0x27381C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_form_apply(Cpu*); SYNC_OUT; msr_coop_form_apply(c); }', '#endif']),
    # 2P: both brothers on the world map (coop_test.c "The world map"); 0x25B784 answers with player
    # two's start form while his map model is built, and 0x290B10 below gives his archives a holder.
    0x188DA8: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_map_init(Cpu*, u32); SYNC_OUT; if (msr_coop_map_init(c, r0)) { c->pc = r14; return; } }', '#endif']),
    0x25B784: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_start_form(void); int f_ = msr_coop_start_form(); if (f_ >= 0) { r0 = (u32)f_; SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x133E60: ('ldrb', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_model_control(Cpu*, u32); SYNC_OUT; msr_coop_model_control(c, r0); }', '#endif']),
    0x2173A4: ('vstr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_spotlight(Cpu*, u32); SYNC_OUT; msr_coop_spotlight(c, r13); }', '#endif']),
    # CourseSelectPlayer's RunCourseSelect update sets the skeletal animation rate in s0.
    0x212CE0: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_map_run_rate(Cpu*); SYNC_OUT; msr_coop_map_run_rate(c); }', '#endif']),
    0x27F23C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_start_action(Cpu*, u32, u32); SYNC_OUT; if (msr_coop_start_action(c, r0, r1)) { c->pc = r14; return; } }', '#endif']),
    # Peach's animation sound cues already have Mario and Luigi recordings in the audio archive.
    # Choose between the paired IDs when the game builds the request, before the audio thread.
    0x1C25E4: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_peach_voice(Cpu*, u32);',
                        '  if (r2 >= 0x01000762u && r2 <= 0x01000765u) {',
                        '    SYNC_OUT; r2 = msr_coop_peach_voice(c, r2);',
                        '  } }', '#endif']),
    # 2P: separate voices. The sound start-info object for Luigi (0x41E270, vtable 0x3D1894; Mario's
    # is 0x3E2700, which does nothing) sends a player voice to Luigi's bank as it starts (0x3448C8,
    # r1 the sound's request). With it installed for both (coop_test.c voice_frame), it acts only for
    # the player who is Luigi; player two's voices get a start info of their own (another sound player).
    0x3448C8: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_voice_start(u32); if (!msr_coop_voice_start(r1)) { SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    # Attribute the initialized sequence to its voice request. Reset recycled sequence players.
    0x1C248C: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_voice_sequence_start(u32); msr_coop_voice_sequence_start(r4); }', '#endif']),
    0x2BF56C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_voice_sequence_reset(u32); msr_coop_voice_sequence_reset(r0 + 0xF4u); }', '#endif']),
    # Read the speaker's form for global variable 0 (sequence variable index 16).
    0x214880: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_voice_sequence_form(u32);',
                      '  if (r1 == 16u) { int small = msr_coop_voice_sequence_form(r0); if (small >= 0) { r4 = (u32)small; goto L_00214914; } } }', '#endif']),
    # The sequence comparison opcodes read the variable through r5 with r9 (sb) the sequence.
    **{address: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_voice_sequence_variable(u32, u32, u32);',
                         '  r0 = msr_coop_voice_sequence_variable(r9, r5, r0); }', '#endif'])
       for address in (0x341124, 0x341238, 0x341258, 0x341268, 0x341278, 0x341288)},
    # 2P: the scene resource heap (0x24F33C) takes its size from the scene's settings, 8 MB by
    # default. Some scenes (world maps) ask for less and have no room left for Luigi's models.
    0x24F438: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_scene_heap(u32, u32); r1 = msr_coop_scene_heap(r1, r5); }', '#endif',
                        '#ifdef _WIN32', '{ extern int msr_coop_defer_map_preload(Cpu*, u32, u32);',
                        '  if (rd32(r13 + 0x3Cu) == 0x1E3198u) { SYNC_OUT;',
                        '    if (msr_coop_defer_map_preload(c, r1, r5)) { r0 = 0; goto L_0024F454; } } }',
                        '#endif']),
    # 2P: the scene's player one (getter 0x189158 returns [0x28E680()]+0x5C), as each caller gets
    # it ([sp+4] is the caller's return address; through 0x27A5C4, player one's position, [sp+12]
    # is who asked for it): the camera's reads get the player in the lead.
    # A GhostPlayer normally reads the scene-wide recorder and player-one position.
    # Pair it on initialization and route its native record and playback per player.
    0x12C6EC: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_cosmic_init(Cpu*, u32, u32); SYNC_OUT; msr_coop_cosmic_init(c, r0, r1); }', '#endif']),
    0x18D638: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_cosmic_record(Cpu*, u32); SYNC_OUT; if (msr_coop_cosmic_record(c, r0)) { c->pc = r14; return; } }', '#endif']),
    0x12C83C: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_cosmic_update(Cpu*, u32); SYNC_OUT; if (msr_coop_cosmic_update(c, r0)) { c->pc = r14; return; } }', '#endif']),
    0x12C8B8: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern u32 msr_coop_cosmic_position(u32, u32); r0 = msr_coop_cosmic_position(r4, r0); }', '#endif']),
    0x12C8D4: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                      '{ extern u32 msr_coop_cosmic_history(u32, u32); r0 = msr_coop_cosmic_history(r4, r0); }', '#endif']),
    0x129470: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_cosmic_note_model(u32); msr_coop_cosmic_note_model(r0); }', '#endif']),
    0x1E83C0: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern void msr_coop_cosmic_model(Cpu*, u32, u32); SYNC_OUT; msr_coop_cosmic_model(c, r4, r7); }', '#endif']),
    0x12C3C0: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern int msr_coop_cosmic_reject(u32, u32); if (msr_coop_cosmic_reject(r0, r2)) { SYNC_OUT; c->pc = r14; return; } }', '#endif']),
    0x189168: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_player_one(Cpu*, u32, u32); r0 = msr_coop_player_one(c, r0, r13); }', '#endif']),
    # Scope enemy targeting and player-two input to each actor's movement and control callbacks.
    **{site: ('blx', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_actor_step(Cpu*, u32, u32, u32); SYNC_OUT;',
                      f'  if (msr_coop_actor_step(c, r0, r1, 0x{site + 4:X}u)) {{',
                      f'    if (c->pc != 0x{site + 4:X}u) {{ msr_unwind(c, 0x{site:X}u, 0x{site + 4:X}u); return; }}',
                      f'    SYNC_IN; goto L_{site + 4:08X}; }} }}', '#endif'])
       for site in (0x3368E8, 0x3368FC)},
    # diag: a position found inside a DeathArea (0x26D264 returning, r4 the position)
    0x26D28C: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_death_area(u32, u32, u32); msr_coop_death_area(r0, r4, rd32(r13 + 12u)); }', '#endif']),
    # 2P: after the scrolling camera builds its frustum, check each player with a separate timer.
    0x35EEAC: ('ldrb', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_coop_scroll_deaths(Cpu*, u32); SYNC_OUT;',
                         '  int result = msr_coop_scroll_deaths(c, r4);',
                         '  if (result == 2) goto L_0035EF64; if (result == 1) goto L_0035EF44; }', '#endif']),
    # diag: the player placement call (0x2698A4, r0 the action controller), with its callers
    0x2698A4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_place(u32, u32, u32); msr_coop_note_place(r0, r14, r13); }',
                       '{ extern void msr_coop_goal_mirror(Cpu*, u32, u32, u32, u32);',
                       '  extern void msr_coop_portal_mirror(Cpu*, u32, u32, u32, u32); SYNC_OUT;',
                       '  msr_coop_goal_mirror(c, r0, r1, r14, 0x2698A4u);',
                       '  extern u32 msr_coop_warp_primary_position(u32, u32, u32, u32);',
                       '  msr_coop_portal_mirror(c, r0, r1, r14, 0x2698A4u);',
                       '  r1 = msr_coop_warp_primary_position(r0, r1, r14, r13); }', '#endif']),
    # A frame heap allocation that does not fit (0x2F3194, before calling the heap's failure
    # handler, which Breaks): name the heap, the size and the room left in the receipt.
    0x2F32C0: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_heap_full(u32, u32); msr_heap_full(r6, r7); }', '#endif']),
    # 2P trace: messages to pipes (r1 message, r2 sender's sensor).
    0x2F5680: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_trace_message(u32, u32, u32); msr_coop_trace_message(r4, r1, r2); }', '#endif']),
    # 2P trace (MSR_COOP_TRACE): the course's note blocks and pipes, r0 being the new actor
    # before its constructor (BlockNote 0x31A818, Dokan 0x2F62F8) runs.
    0x398A5C: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_actor(int, u32); msr_coop_note_actor(0, r0); }', '#endif']),
    0x397FB4: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_actor(int, u32); msr_coop_note_actor(1, r0); }', '#endif']),
    0x398944: ('bl', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_note_actor(int, u32); msr_coop_note_actor(2, r0); }', '#endif']),
    # TreeA and WarpDoor keep the sender in r5. WarpDoorKinopio uses r6.
    0x2786F4: ('ldr', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_tree_player(u32, u32);',
                        '  u32 from = rd32(r13 + 4u);',
                        '  if (from == 0x177274u || from == 0x3194C8u) r0 = msr_coop_tree_player(r0, r5);',
                        '  if (from == 0x315770u) r0 = msr_coop_tree_player(r0, r6); }', '#endif']),
    # The game's Mii setup: without the system Mii Data archive (sys_0004009B00010202.romfs, from
    # the user's own 3DS) its resource parser reads an unfilled buffer and crashes. Returning 2 (the
    # function's own "cannot" result, as for null arguments) makes the caller at 0x1EBF60 carry on
    # without Miis.
    0x10D298: ('push', ['{', '  extern int msr_mii_data_present(void);',
                        '  if (!msr_mii_data_present()) { r0 = 2u; SYNC_OUT; c->pc = r14; return; }', '}']),
    # File select (state at 0x35CBC0): when the Mii library finds no personal Mii (0x32600C < 0)
    # the game opens its "NotCreatedMyMii" dialog ([this+0x6C], made at 0x14BCD4) on every start,
    # and after OK goes to the state at [0x35CC80] (0x35CD68). The port has no Mii database, so it
    # goes there straight away: the same state as pressing OK, without the dialog.
    0x35CC3C: ('ldr', ['r0 = r4; r1 = rd32(0x35CC80u); goto L_0035CC54;']),
    # Let the shared player picker run after either input method confirms a file.
    0x354044: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern int msr_player_picker_confirm(Cpu*, u32);',
                       '  if (r0) { SYNC_OUT; if (!msr_player_picker_confirm(c, rd32(r4 + 0x50u))) goto L_00354090; }',
                       '}', '#endif']),
    # WipeHolder's bottom black and white fade actors, and their Appear state (0x3F0350).
    0x1840A4: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_player_picker_set_wipe(u32, int); msr_player_picker_set_wipe(r0 ? rd32(r0 + 4u) : 0, 0); }', '#endif']),
    0x1840D4: ('str', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_player_picker_set_wipe(u32, int); msr_player_picker_set_wipe(r0 ? rd32(r0 + 4u) : 0, 1); }', '#endif']),
    0x35A12C: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_player_picker_update_wipe(u32, int); msr_player_picker_update_wipe(r4, 0); }', '#endif']),
    0x35A13C: ('mov', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_player_picker_update_wipe(u32, int); msr_player_picker_update_wipe(r4, 1); }', '#endif']),
    # The file cache across scene changes (runtime/os/file_cache.c): the clear keeps resident-heap
    # files, new requests reuse emptied slots, and the second-resident step's heap is noted.
    # The frame's draw (F_001CF3F0): the top screen's left image (0x1CF468 to 0x1CF498), its right
    # image (0x1CF49C to 0x1CF4CC: target, clear, the scene's right-eye draw F_00221AD4, transfer)
    # and the bottom screen. The right image is never shown (the 3D slider is 0): with
    # msr_no_right_eye the game does not build it at all (os/hle_hid_gsp.c).
    0x1CF49C: ('ldr', ['{ extern int msr_no_right_eye; if (msr_no_right_eye) goto L_001CF4D0; }']),
    0x1C4EA0: ('push', ['{ extern int msr_fc_clear(Cpu*, u32); SYNC_OUT; if (msr_fc_clear(c, r0)) { c->pc = r14; return; } }']),
    0x289C50: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(14, r1, r0); }', '{ extern void msr_fc_request_heap(u32); extern u32 msr_fc_free_slot(u32); msr_fc_request_heap(r2);',
                        '  u32 s_ = msr_fc_free_slot(r0); if (s_) { SYNC_OUT; c->r[0] = s_; F_00288CF0(c); c->r[0] = s_; c->pc = r14; return; } }']),
    0x2727C4: ('str', ['{ extern u32 msr_fc_model_area(u32, u32); r9 = msr_fc_model_area(rd32(r5 + 0x94u), r9); }']),
    0x2F3104: ('push', ['{ extern void msr_fc_heap_reset(Cpu*, u32); SYNC_OUT; msr_fc_heap_reset(c, r0); }']),
    0x2F30B0: ('push', ['{ extern void msr_fc_heap_reset(Cpu*, u32); SYNC_OUT; msr_fc_heap_reset(c, r0); }']),
    0x1C4F40: ('cmp', ['{ extern int msr_fc_is_empty(u32); if (r1 != 3u && msr_fc_is_empty(r0)) r1 = 3u; }']),
    # the course table (CourseList.byml) just fetched, before F_0016A114 reads it: the test option
    # that swaps World 1's courses with another world's (runtime/os/file_cache.c)
    # "Is this file new?" (F_00264D18: the file's owner Mii, record +0x20, all zero). Without the
    # system's Mii data the premade Mii a new file gets is empty, so a saved file showed "New Game"
    # and was created again at every start. A file with a creation date (record +0x28, set when the
    # game creates a file, and saved) is not new either.
    # The file select's Mii head (F_00264BDC: holder, [holder] the file's record): a saved file whose
    # owner Mii is empty (made without Mii data) takes the user's own Mii, when one is supplied
    # (mii.cfsd, runtime/os/hle_fs_cfg.c); the game then saves it with the file.
    0x264BDC: ('push', ['{ extern void msr_user_mii(u32); msr_user_mii(rd32(r0)); }']),
    0x264D18: ('push', ['{ u32 m_ = rd32(r0 + 0x20u); int ex_ = 0;',
                        '  for (u32 i_ = 0; i_ < 0x60u && !ex_; i_++) if (rd8(m_ + i_)) ex_ = 1;',
                        '  if (rd32(r0 + 0x28u) | rd32(r0 + 0x2Cu)) ex_ = 1;',
                        '  r0 = ex_ ? 0u : 1u; SYNC_OUT; c->r[0] = r0; c->pc = r14; return; }']),
    # The 3D mode guide (layout GuideView3D: two "3D" buttons at the top screen's bottom left at the
    # start of a course, touched on a 3DS to change the 3D camera mode; shown greyed with the 3D
    # slider down). Its appear function (F_0012CC84, called at course starts and after the pause
    # menu) returns at once: the guide stays in its hidden first state. A Switch has no 3D screen.
    # sound effects by name (F_002710B8: player, name reference, ...): rumble on some (hle_hid_gsp.c)
    # widescreen: the top screen's camera projections (F_001E4494, F_001E4588: fovy from the camera,
    # aspect the constant 400/240, then the frustum the game culls with) get a wider aspect, so the
    # extra width is really drawn (os/hle_hid_gsp.c msr_wide_aspect, 1 or 16/15)
    # A layout pane's animation list (F_002B688C) reached a freed node (guest address 0x14) on the
    # Switch with the Mii data on, at the pause menu's "Return to course selection?": the walk stops
    # at a node outside game memory instead of crashing (logged once).
    0x2B68B0: ('ldrb', ['{ if (r4 < 0x100000u || r4 >= 0x20000000u) { extern void msr_bad_node(u32, u32); msr_bad_node(r4, r5); goto L_002B68F8; } }']),
    # ... and the projection they built (on the stack, before F_00295850 copies it into the camera):
    # the renderer tells the main cameras' draws from other 3D draws by it (widescreen)
    0x1E450C: ('add', ['{ extern void msr_main_proj_set(int, u32); msr_main_proj_set(0, r13 + 8u); }']),
    0x1E4704: ('add', ['{ extern void msr_main_proj_set(int, u32); msr_main_proj_set(1, r13 + 0x60u); }']),
    # widescreen: the world camera (F_002DC614: frustum bounds left, right, bottom, top, near, far set
    # by F_002958F8 at every update, then its eye matrices built from them) gets 16/15 the width
    # before the matrices are built, so the extra width is really drawn and nothing at the new edges
    # is culled; the renderer leaves its draws unsqueezed (os/hle_hid_gsp.c msr_wide_world, dk_pica.c)
    0x2DC68C: ('add', ['{ extern void msr_wide_world(u32); msr_wide_world(r10); }']),
    # Right stick camera: the course camera's sideways turn (F_00140408, a step of its camera
    # (F_002776xx): s0 the angle it turns toward, from the D-pad, +-30 degrees; the camera eases to it
    # and is turned about the player by it) gets the port's own angle added (os/hle_hid_gsp.c
    # msr_cam_target); the camera's reset (F_00140558) starts it over.
    0x2776A0: ('ldrb', ['#if defined(_WIN32) || defined(__SWITCH__)',
                        '{ extern void msr_coop_portal_camera_cut(u32); msr_coop_portal_camera_cut(r4); }', '#endif']),
    0x148F00: ('cmp', ['#if defined(_WIN32) || defined(__SWITCH__)',
                       '{ extern u32 msr_coop_portal_camera_blend(u32); r6 = msr_coop_portal_camera_blend(r6); }', '#endif']),
    0x140408: ('push', ['{ extern void msr_course_frame(Cpu*); extern void msr_cam_pitch(u32); SYNC_OUT; msr_course_frame(c); msr_cam_pitch(r1); }',
                        '#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_camera_frame(u32); msr_coop_camera_frame(r1); }', '#endif']),
    0x140530: ('pop', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern void msr_coop_hud_camera(u32); msr_coop_hud_camera(r5); }', '#endif']),
    # the item box HUD just made (F_00158A00: r5, its vtable stored): the item box cheat refills it
    0x158A38: ('str', ['{ extern u32 msr_item_hud; msr_item_hud = r5; }']),
    0x140460: ('vcmp.f32', ['{ extern u32 msr_cam_target(u32); c->vfp.s[0] = msr_cam_target(c->vfp.s[0]); }']),
    0x140558: ('mov', ['{ extern void msr_cam_reset(void); msr_cam_reset(); }']),
    0x1E44B4: ('vmul.f32', ['{ extern float msr_wide_aspect; union { u32 u; float f; } a_; a_.u = c->vfp.s[18]; a_.f *= msr_wide_aspect; c->vfp.s[18] = a_.u; }']),
    0x1E4614: ('vldr', ['{ extern float msr_wide_aspect; union { u32 u; float f; } a_; a_.u = c->vfp.s[21]; a_.f *= msr_wide_aspect; c->vfp.s[21] = a_.u; }']),
    0x2710B8: ('push', ['{ extern void msr_se_played(u32); msr_se_played(r1); }']),
    0x12CC84: ('push', ['{ SYNC_OUT; c->pc = r14; return; }']),
    # ... and its other show (F_0012CCB0, through F_002CF48C: a 3D mode change, D-pad up or down, and
    # course starts) returns at once too
    0x12CCB0: ('push', ['{ SYNC_OUT; c->pc = r14; return; }']),
    # ... and its update's 3D mode part (F_0012CD38, after F_0012CEA8 in the update F_0012CD20), which
    # plays the mode-change animation itself when the D-pad changes the 3D mode
    0x12CD38: ('push', ['{ SYNC_OUT; c->pc = r14; return; }']),
    # ... and the D-pad's 3D mode change (the function at 0x12CF80: the camera's mode changed, then
    # the guide shown from 0x12CFFC): straight to its end, the mode change itself kept
    0x12CFFC: ('ldr', ['{ goto L_0012D06C; }']),
    0x12CF30: ('ldr', ['{ goto L_0012D06C; }']),   # its other branch's show (0x12CF30-0x12CF78)
    # The other 3D guide layout (Guide3D, made by F_0031095C, shown on courses' starts): its appear
    # (F_0031088C, vtable 0x3D35B8 [1]) returns at once too; users check its alive flag first.
    0x31088C: ('push', ['{ SYNC_OUT; c->pc = r14; return; }']),
    0x16A170: ('str', ['{ extern void msr_world_swap(void); msr_world_swap(); }']),
    0x154E78: ('bl', ['{ extern void msr_fc_warm(int); msr_fc_warm(1); }']),
    0x154E7C: ('cmp', ['{ extern void msr_fc_warm(int); msr_fc_warm(0); }']),
    # Cheat "Moon jump" (port menu): the store of Mario's velocity (r1, r2, r3 = x, y, z) gets an
    # upward y while B is held: msr_cheat_moonjump holds that speed as float bits (0: off). The
    # community Action Replay code for this game uses 32.0.
    # Probe tracing of the resource system (MSR_RESLOG=1, runtime/os/hle_hid_gsp.c msr_dbg_res): archive
    # loads (F_002DDD10), resource searches (F_00290690) and their misses, holder init/clear (F_00290858).
    0x2DDD10: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(1, r1, r0); }']),
    0x290690: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(2, r1, r0); }']),
    0x2907C8: ('add', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(3, 0, 0); }']),
    0x290B10: ('push', ['#if defined(_WIN32) || defined(__SWITCH__)', '{ extern u32 msr_coop_archive_holder(u32, u32); r2 = msr_coop_archive_holder(r0, r2); }', '#endif',
                        '{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(6, r14, 0); msr_dbg_res(5, r1, r2); }']),
    0x289DD4: ('ldr', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(7, r11, r6); }']),
    0x289DEC: ('ldr', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(8, r11, r6); }']),
    0x1BF658: ('ldr', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(9, r13, r14); }']),
    0x109264: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(9, r13, r14); msr_dbg_res(12, r1, r0); }']),
    0x109280: ('movs', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(13, r0, 0); }']),
    0x154DB0: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(15, r0, r14); }']),
    0x1BB8FC: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(16, r0, r14); }']),
    0x1E3150: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(17, r0, r14); }']),
    0x290858: ('push', ['{ extern void msr_dbg_res(int, u32, u32); msr_dbg_res(4, r0, r1); }']),
    0x258EA4: ('stm', ['{ extern volatile u32 msr_cheat_moonjump; extern u32 msr_buttons;',
                       '  if (msr_cheat_moonjump && (msr_buttons & 2u)) r2 = msr_cheat_moonjump; }']),
}


def gen_function(prog, fn, stats, problems):
    out = ['void %s(Cpu* __restrict c) {' % fname(fn.addr)]
    out += ['  ' + l for l in regs.declare_in()]
    hooks = FnHooks(prog, fn, stats)
    addrs = sorted(fn.insns)
    if addrs and addrs[0] != fn.addr:
        # Code reached by a branch lies below the entry: start at the entry, not the lowest address.
        out.append('  goto L_%08X;' % fn.addr)
        stats['entry_not_first'] += 1
    for k, a in enumerate(addrs):
        ins = fn.insns[a]
        out.append('L_%08X: // %s %s' % (a, ins.mnem, ins.op_str))
        if a in PRE_PATCHES and not ins.thumb:   # ARM code; a Thumb function misfound over it is left alone
            want, lines = PRE_PATCHES[a]
            if ins.mnem != want:
                raise SystemExit('pre-patch at %08X expects %s, found %s %s' % (a, want, ins.mnem, ins.op_str))
            out += ['  ' + l for l in lines]
            stats['pre_patched'] += 1
        if a in PATCHES:
            if ins.mnem != PATCH_EXPECT[a]:
                raise SystemExit('patch at %08X expects %s, found %s %s' % (a, PATCH_EXPECT[a], ins.mnem, ins.op_str))
            out += ['  ' + l for l in PATCHES[a]]
            stats['patched'] += 1
            nxt = a + ins.size
            following = addrs[k + 1] if k + 1 < len(addrs) else None
            if following != nxt and nxt in fn.insns:
                out.append('  goto L_%08X;' % nxt)
            continue
        try:
            body = emit.emit(ins, hooks)
        except emit.Unsupported as ex:
            problems[str(ex)] += 1
            e = emit.Emit(ins, hooks)
            hooks.unknown(e, 'untranslated %s' % ins.mnem)
            body = ['{'] + ['  ' + l for l in e.out] + ['}']
        out += ['  ' + l for l in body]
        nxt = a + ins.size
        following = addrs[k + 1] if k + 1 < len(addrs) else None
        if following != nxt and can_fall_through(ins):
            if nxt in fn.insns:
                out.append('  goto L_%08X;' % nxt)
            elif nxt in prog.entries:
                e = emit.Emit(ins, hooks)
                hooks.tail(e, nxt)
                out += ['  ' + l for l in e.out]
            else:
                e = emit.Emit(ins, hooks)
                hooks.unknown(e, 'fell off the end')
                out += ['  ' + l for l in e.out]
                stats['fall_off'] += 1
    out.append('}')
    # Labels nobody jumps to are fine; silence the warning in the build flags.
    return out


def can_fall_through(ins):
    """False for instructions that always leave (unconditional branch, return, table)."""
    from capstone import arm as A
    if ins.cc not in (A.ARM_CC_AL, A.ARM_CC_INVALID):
        return True
    if ins.id in (A.ARM_INS_B, A.ARM_INS_BX):
        return False
    if decode.writes_pc(ins):
        return False
    if ins.id == A.ARM_INS_UDF:
        return False
    return True


def main():
    extract, functions_csv, out_dir = sys.argv[1:4]
    extra = sys.argv[4] if len(sys.argv) > 4 else None
    prog = decode.load(extract, functions_csv, extra).run()
    os.makedirs(out_dir, exist_ok=True)
    stats = collections.Counter()
    problems = collections.Counter()
    header = ['#include "msr_cpu.h"', '#define DECL(a) void a(Cpu* __restrict c);']
    decls = ['void %s(Cpu* __restrict c);' % fname(a) for a in sorted(prog.functions)]
    open(os.path.join(out_dir, 'functions.h'), 'w').write('#pragma once\n#include "msr_cpu.h"\n' + '\n'.join(decls) + '\n')
    unit, size, n_units = [], 0, 0

    def flush():
        nonlocal unit, size, n_units
        if not unit:
            return
        path = os.path.join(out_dir, 'unit_%03d.c' % n_units)
        open(path, 'w').write('#include "functions.h"\n' + '\n'.join(unit) + '\n')
        n_units += 1
        unit, size = [], 0

    for a in sorted(prog.functions):
        lines = gen_function(prog, prog.functions[a], stats, problems)
        text = '\n'.join(lines)
        unit.append(text)
        size += len(text)
        if size >= UNIT_BYTES:
            flush()
    flush()
    # Function table for the runtime: sorted addresses (bit 0 = Thumb) and pointers.
    tab = ['#include "functions.h"', 'const unsigned msr_fn_count = %d;' % len(prog.functions),
           'const u32 msr_fn_addr[] = {']
    tab += ['  0x%08Xu,' % (a | (1 if prog.functions[a].thumb else 0)) for a in sorted(prog.functions)]
    tab += ['};', 'void (*const msr_fn_ptr[])(Cpu* __restrict) = {']
    tab += ['  %s,' % fname(a) for a in sorted(prog.functions)]
    tab += ['};']
    open(os.path.join(out_dir, 'table.c'), 'w').write('\n'.join(tab) + '\n')
    print('functions %d, units %d' % (len(prog.functions), n_units))
    print('stats', dict(stats))
    print('untranslated', sum(problems.values()))
    for k, v in problems.most_common():
        print('  ', v, k)


if __name__ == '__main__':
    main()
