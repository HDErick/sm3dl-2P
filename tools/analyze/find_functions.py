#!/usr/bin/env python3
"""Finds the functions of code.bin for the generator (tools/gen).

Sources, in order of trust:
  entry   the process entry point (start of text)
  call    targets of bl/blx with an immediate, from functions already found
  pool    words in a found function's literal pools that point into text (callbacks, vtables
          built in code); kept only if the code there decodes as a plausible function
  data    words in rodata/data that point into text (vtables, function tables); same check
  gap     code nothing above reaches: the first plausible instruction after each covered run,
          if it starts with a prologue

Output: CSV (address, mode, found_by) and a report of gaps left uncovered.

Usage: python3 find_functions.py <extract dir> <out dir>
"""
import collections
import csv
import json
import os
import pathlib
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gen'))
import capstone  # noqa: E402
from capstone import arm as A  # noqa: E402
import decode  # noqa: E402

TEXT = decode.TEXT_BASE


class Finder:
    def __init__(self, extract):
        d = pathlib.Path(extract)
        self.code = (d / 'code.bin').read_bytes()
        self.layout = json.loads((d / 'layout.json').read_text())
        self.prog = decode.Program(self.code, self.layout, {})
        self.text_end = self.prog.text_end
        self.found_by = {}
        self.covered = {}     # insn addr -> function addr
        self.rejected = collections.Counter()
        self.mode_fixes = 0
        self.banned = set()   # pointer-found entries dropped as other-mode code: never re-added

    # ---- plausibility of an address as a function start -----------------------------------
    def plausible(self, addr, thumb, limit=400):
        """Linear decode from addr, following only fall-through: valid if every instruction
        decodes and the run ends in a return, an unconditional branch or a table jump."""
        if not (TEXT <= addr < self.text_end) or (addr & (1 if thumb else 3)):
            return False
        head = self.code[addr - TEXT:addr - TEXT + 12]
        if sum(1 for b in head if 0x20 <= b < 0x7F or b in (0, 9, 10)) >= 11:
            return False   # text (strings kept in the code segment), not code
        pc = addr
        for _ in range(limit):
            if pc >= self.text_end:
                return False
            ins = self.prog.decode_one(pc, thumb)
            if ins is None:
                return False
            w = ins.raw
            if thumb and (ins.size == 4 and ins.id not in (A.ARM_INS_BL, A.ARM_INS_BLX)
                          or ins.mnem.startswith('v') or ins.id in (A.ARM_INS_CBZ, A.ARM_INS_CBNZ, A.ARM_INS_IT)):
                return False   # Thumb-2 only: the ARM11 (ARMv6K) has 16-bit Thumb plus bl/blx
            if (not thumb and w == b'\0\0\0\0') or ins.id in (A.ARM_INS_UDF,):
                return False
            if not thumb and (struct.unpack('<I', w)[0] >> 28) == 0xF and \
                    ins.id not in (A.ARM_INS_BLX, A.ARM_INS_PLD, A.ARM_INS_CLREX, A.ARM_INS_DMB):
                return False
            if ins.id in (A.ARM_INS_MRC, A.ARM_INS_MCR, A.ARM_INS_CDP, A.ARM_INS_LDC, A.ARM_INS_STC,
                          A.ARM_INS_MSR, A.ARM_INS_SRSDA, A.ARM_INS_RFEDA):
                if not (ins.id == A.ARM_INS_MRC and 'c13' in ins.op_str):  # TLS read
                    return False
            kind, _ = decode.classify(ins, self.prog)
            uncond = ins.cc in (A.ARM_CC_AL, A.ARM_CC_INVALID)
            if kind in ('return', 'jump', 'table', 'ijump') and uncond:
                return True
            if kind == 'stop':
                return False
            pc += ins.size
        return True

    @staticmethod
    def prologue(ins):
        if ins is None:
            return False
        if ins.id in (A.ARM_INS_PUSH,) or (ins.id == A.ARM_INS_STMDB and ins.op_str.startswith('sp!')):
            return True
        if ins.id == A.ARM_INS_VPUSH:
            return True
        if ins.id == A.ARM_INS_SUB and ins.op_str.startswith('sp, sp'):
            return True
        return False

    # ---- discovery -------------------------------------------------------------------------
    def add(self, addr, thumb, how):
        if addr in self.prog.entries:
            return False
        if how != 'call' and (addr, thumb) in self.banned:
            return False
        self.prog.entries[addr] = thumb
        self.found_by[addr] = how
        return True

    def walk_new(self, todo):
        """Walks functions not yet walked; returns their literal-pool and call targets."""
        calls, pool = [], []
        for addr in todo:
            fn = decode.Function(addr, self.prog.entries[addr])
            self.prog.walk(fn)
            self.prog.functions[addr] = fn
            for a in fn.insns:
                self.covered.setdefault(a, addr)
            for t, thumb in fn.calls:
                calls.append((t & ~1, thumb))
            for t, thumb in fn.tailcalls:
                calls.append((t & ~1, thumb))
            for ins in fn.insns.values():
                v = self.pc_relative_value(fn, ins)
                if v is not None:
                    pool.append(v)
                if ins.id == A.ARM_INS_LDR and len(ins.operands) == 2 and \
                        ins.operands[1].type == A.ARM_OP_MEM and ins.operands[1].mem.base == A.ARM_REG_PC:
                    base = ((ins.addr + 4) & ~3) if ins.thumb else ins.addr + 8
                    la = base + ins.operands[1].mem.disp
                    if TEXT <= la < self.text_end - 3:
                        pool.append(struct.unpack_from('<I', self.code, la - TEXT)[0])
        return calls, pool

    def pc_relative_value(self, fn, ins):
        """Addresses built from pc: `adr rd, label` (add/sub rd, pc, #k) and the position-independent
        `ldr rm, =k` ... `add rd, pc, rm` (value pc + k). Returns the value or None."""
        if ins.id not in (A.ARM_INS_ADD, A.ARM_INS_SUB, A.ARM_INS_ADR) or ins.cc not in (A.ARM_CC_AL, A.ARM_CC_INVALID):
            return None
        ops = ins.operands
        pc = ((ins.addr + 4) & ~3) if ins.thumb else ins.addr + 8
        if ins.id == A.ARM_INS_ADR and len(ops) == 2 and ops[1].type == A.ARM_OP_IMM:
            return (pc + ops[1].imm) & 0xFFFFFFFF
        if len(ops) != 3 or ops[1].type != A.ARM_OP_REG or ops[1].reg != A.ARM_REG_PC:
            return None
        if ops[2].type == A.ARM_OP_IMM:
            k = ops[2].imm
            return (pc + k if ins.id == A.ARM_INS_ADD else pc - k) & 0xFFFFFFFF
        if ins.id != A.ARM_INS_ADD or ops[2].type != A.ARM_OP_REG or ops[2].shift.type != A.ARM_SFT_INVALID:
            return None
        rm = ops[2].reg
        step = 2 if ins.thumb else 4
        for back in range(1, 17):
            p = fn.insns.get(ins.addr - step * back)
            if p is None:
                return None
            if p.id == A.ARM_INS_LDR and len(p.operands) == 2 and p.operands[0].reg == rm and \
                    p.operands[1].type == A.ARM_OP_MEM and p.operands[1].mem.base == A.ARM_REG_PC:
                lpc = ((p.addr + 4) & ~3) if p.thumb else p.addr + 8
                la = lpc + p.operands[1].mem.disp
                if not (TEXT <= la < self.text_end - 3):
                    return None
                return (pc + struct.unpack_from('<I', self.code, la - TEXT)[0]) & 0xFFFFFFFF
            if any(o.type == A.ARM_OP_REG and o.reg == rm and o.access & capstone.CS_AC_WRITE for o in p.operands):
                return None
        return None

    def candidate_word(self, w, how):
        if not (TEXT <= w < self.text_end):
            return
        thumb = bool(w & 1)
        a = w & ~1
        if a in self.prog.entries:
            return
        if a in self.covered:
            # Points inside a found function: usually a label or data, so skipped, unless it opens
            # with a prologue. Then it is a real start that a function decoded from data before it
            # ran into (SM3DL: 0x178860 after a string, in the vtable at 0x3CCCE4).
            if not (self.prologue(self.prog.decode_one(a, thumb)) and self.plausible(a, thumb)):
                self.rejected[how + ':inside'] += 1
                return
            self.add(a, thumb, how + '-inside')
            return
        if not thumb and a & 3:
            self.rejected[how + ':misaligned'] += 1
            return
        if self.plausible(a, thumb):
            self.add(a, thumb, how)
        else:
            self.rejected[how + ':implausible'] += 1

    def descend(self, pending_words):
        while True:
            todo = [a for a in self.prog.entries if a not in self.prog.functions]
            if not todo and not pending_words:
                return
            calls, pool = self.walk_new(todo)
            for t, thumb in calls:
                if not (TEXT <= t < self.text_end):
                    continue
                if t not in self.prog.entries:
                    self.add(t, thumb, 'call')
                elif self.prog.entries[t] != thumb and self.found_by[t] in ('data', 'pool', 'gap', 'data-inside', 'pool-inside'):
                    # a direct call states the mode; a pointer's bit 0 can be data
                    self.prog.entries[t] = thumb
                    self.found_by[t] = 'call'
                    self.prog.functions.pop(t, None)
                    self.mode_fixes += 1
            words = [(w, 'pool') for w in pool] + pending_words
            pending_words = []
            for w, how in words:
                self.candidate_word(w, how)

    def data_words(self):
        out = []
        for key in ('rodata', 'data'):
            seg = self.layout[key]
            off = seg['addr'] - TEXT
            for o in range(off, off + seg['size'] - 3, 4):
                out.append((struct.unpack_from('<I', self.code, o)[0], 'data'))
        return out

    def gaps(self):
        """Uncovered byte runs inside text, as (start, end)."""
        cov = bytearray(self.text_end - TEXT)
        for fn in self.prog.functions.values():
            for a, ins in fn.insns.items():
                o = a - TEXT
                cov[o:o + ins.size] = b'\1' * ins.size
        return [(TEXT + m.start(), TEXT + m.end()) for m in re.finditer(rb'\x00+', bytes(cov))]

    def fill_gaps(self):
        added = 0
        for start, end in self.gaps():
            for mode_thumb, step in ((False, 4), (True, 2)):
                a = (start + step - 1) & ~(step - 1)
                hit = False
                while a < end:
                    ins = self.prog.decode_one(a, mode_thumb)
                    if self.prologue(ins) and self.plausible(a, mode_thumb):
                        self.add(a, mode_thumb, 'gap')
                        added += 1
                        hit = True
                        break
                    a += step
                if hit:
                    break
        return added

    # The constructor table: self-relative words, called by a loop that runs
    #   ldr r0, [r4]; add lr, pc, #4; add r0, r0, r4; mov pc, r0
    # with r4 and r5 (start and end) set up as `ldr rX, [pc, #k]; add rX, pc, rX` before it.
    CTOR_LOOP = struct.pack('<4I', 0xE5940000, 0xE28FE004, 0xE0800004, 0xE1A0F000)

    def ctor_words(self):
        out = []
        i = self.code.find(self.CTOR_LOOP)
        while 0 <= i < self.text_end - TEXT:
            regs = {}
            for back in range(4, 0x40, 4):
                a = TEXT + i - back
                ins = self.prog.decode_one(a, False)
                nxt = self.prog.decode_one(a + 4, False)
                if ins and nxt and ins.id == A.ARM_INS_LDR and ins.operands[1].mem.base == A.ARM_REG_PC and \
                        nxt.id == A.ARM_INS_ADD and nxt.op_str.endswith(', pc, ' + nxt.op_str.split(',')[0]):
                    rd = ins.operands[0].reg
                    k = struct.unpack_from('<I', self.code, a + 8 + ins.operands[1].mem.disp - TEXT)[0]
                    regs.setdefault(rd, (a + 4 + 8 + k) & 0xFFFFFFFF)
            start, end = regs.get(A.ARM_REG_R4), regs.get(A.ARM_REG_R5)
            if start and end and start < end and end - start < 0x10000:
                for a in range(start, end, 4):
                    w = (a + struct.unpack_from('<I', self.code, a - TEXT)[0]) & 0xFFFFFFFF
                    out.append((w, 'ctor'))
                print('constructor table %08X..%08X: %d entries' % (start, end, (end - start) // 4))
            i = self.code.find(self.CTOR_LOOP, i + 1)
        return out

    def drop_mode_conflicts(self):
        """Pointer-found entries (data, pool, gap) inside another function's code in the other mode
        are data that looked like a pointer (SM3DL: 0x00195E19 in data, an ARM nop at 0x195E18).
        Drops them and re-walks the functions they split. Returns how many were dropped."""
        owner = {}
        for fn in self.prog.functions.values():
            for a in fn.insns:
                owner.setdefault((a, fn.thumb), []).append(fn.addr)
        weak = ('data', 'pool', 'gap', 'data-inside', 'pool-inside')
        bad = []
        for a, thumb in self.prog.entries.items():
            if self.found_by[a] not in weak or (a, not thumb) not in owner:
                continue
            # The game is 99% ARM: a pointer-found Thumb entry over ARM code goes; an ARM entry goes
            # only when the Thumb code over it is a direct call target (bogus Thumb functions decoded
            # from data next to real ARM code dropped 0x2B061C and 0x178860 otherwise).
            if thumb or any(self.found_by.get(o) not in weak for o in owner[(a, True)]):
                bad.append(a)
        badset = set(bad)
        for a in bad:
            self.banned.add((a, self.prog.entries[a]))
            del self.prog.entries[a]
            self.prog.functions.pop(a, None)
            self.found_by.pop(a)
        if bad:
            # re-walk the functions that stopped at a dropped entry (a tail call into it)
            redo = [f.addr for f in self.prog.functions.values()
                    if any((t & ~1) in badset for t, _ in f.tailcalls)]
            for a in redo:
                del self.prog.functions[a]
            self.covered.clear()
            for fn in self.prog.functions.values():
                for x in fn.insns:
                    self.covered.setdefault(x, fn.addr)
            self.walk_new(redo)
        return len(bad)

    def run(self):
        self.add(TEXT, False, 'entry')
        # TreeA's movement routine falls through to this climb-state position update.
        self.add(0x177B70, False, 'entry')
        self.descend(self.ctor_words())
        self.descend(self.data_words())
        print('descent done: %d functions' % len(self.prog.entries), flush=True)
        rounds = 0
        self.dropped = 0
        while True:
            while True:
                before = len(self.prog.entries)
                n = self.fill_gaps()
                self.descend([])
                rounds += 1
                print('gap round %d: +%d, %d functions' % (rounds, n, len(self.prog.entries)), flush=True)
                # stop when a round adds nothing that stays; cap the rounds in any case
                if not n or len(self.prog.entries) <= before or rounds >= 60:
                    break
            n = self.drop_mode_conflicts()
            self.dropped += n
            print('dropped %d other-mode entries, %d functions' % (n, len(self.prog.entries)), flush=True)
            if not n:
                break
            # pointers rejected as "inside" a dropped function get another look, then the gaps again
            self.descend(self.data_words())
        return rounds


def main():
    extract, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    f = Finder(extract)
    rounds = f.run()
    by = collections.Counter(f.found_by.values())
    with open(os.path.join(out, 'functions.csv'), 'w', newline='') as o:
        w = csv.writer(o)
        w.writerow(['address', 'mode', 'found_by'])
        for a in sorted(f.prog.entries):
            w.writerow(['%08X' % a, 'thumb' if f.prog.entries[a] else 'arm', f.found_by[a]])
    gaps = f.gaps()
    big = [g for g in gaps if g[1] - g[0] >= 64]
    with open(os.path.join(out, 'gaps.txt'), 'w') as o:
        for s, e in gaps:
            o.write('%08X %08X %d\n' % (s, e, e - s))
    ninsns = sum(len(fn.insns) for fn in f.prog.functions.values())
    covered = sum(e - s for s, e in gaps)
    thumb = sum(1 for t in f.prog.entries.values() if t)
    print('functions %d (arm %d, thumb %d), gap rounds %d' % (len(f.prog.entries), len(f.prog.entries) - thumb, thumb, rounds))
    print('found by', dict(by))
    print('instructions %d; text %d bytes, uncovered %d bytes in %d runs (%d runs >= 64 bytes)'
          % (ninsns, f.text_end - TEXT, covered, len(gaps), len(big)))
    print('rejected', dict(f.rejected), 'mode fixed by calls', f.mode_fixes,
          'dropped (other-mode code)', f.dropped)
    ij = sum(len(fn.ijumps) for fn in f.prog.functions.values())
    tb = sum(len(fn.tables) for fn in f.prog.functions.values())
    print('jump tables %d, unresolved indirect jumps %d' % (tb, ij))


if __name__ == '__main__':
    main()
