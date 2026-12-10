// Experimental second player using the USA Rev 1 course's own player constructor.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bottom_screen.h"
#include "msr_cpu.h"
#include "msr_log.h"
#include "sched.h"

void F_002932A8(Cpu* c);
void F_002768A4(Cpu* c);
void F_00131AB4(Cpu* c);
void F_00177D90(Cpu* c);
void F_001779E0(Cpu* c);
void F_001E2DA8(Cpu* c);
void F_001E2DB4(Cpu* c);
void F_00177B70(Cpu* c);

enum {
    SCENE_MANAGER = 0x003e23c4,
    PLAYER_VTABLE = 0x003c6828,
    LUIGI_MODELS = 0x003b9534,
    LUIGI_VOICE = 0x0042f2c0,
    HIT_SENSOR_ACTOR = 0x28,
    PLAYER_INPUT = 0x78,
    PLAYER_CLIMB_CONTROLLER = 0x94,
    TREE_CLIMB_STATE = 0x60,
    TREE_CLIMB_STATE_SIZE = 0x24,
    TREE_CLIMBER = 0x10,
};

s16 msr_luigi_circle_x, msr_luigi_circle_y;
static Cpu* luigi_tree_input;
static int enabled = -1;
static int spawning, entered_course, trace_positions;
static u32 mario, luigi;
static unsigned last_second;
static u64 boot_right_until;
extern volatile unsigned msr_scene_changes;
static unsigned player_scene;
extern int msr_draw_this_frame;

static int test_enabled(void) {
    if (enabled < 0) {
        const char* mode = getenv("MSR_COOP_W1_1");
        enabled = mode && !strcmp(mode, "1");
        trace_positions = enabled && getenv("MSR_COOP_TRACE") != NULL;
    }
    return enabled;
}

u32 msr_coop_model_capacity(u32 capacity) {
    // The course preallocates model-name groups for its normal resource scan. The second
    // player adds another set of character models and the guest appends them without a bound check.
    return test_enabled() && capacity < 4096 ? capacity + 32 : capacity;
}

// Co-op no longer drives the menus into World 1-1: both players start on the world map the
// save opens on, and Luigi joins whatever scene creates a player.
int msr_coop_boot_pending(void) {
    return 0;
}

void msr_coop_note_world_map(const u32* pixels) {
    const BottomScreen map = {pixels, 320, 1};
    if (!is_green(bottom_pixel(&map, 160, 60)) || !is_light(bottom_pixel(&map, 62, 10)) ||
        !is_light(bottom_pixel(&map, 8, 232)) || !is_light(bottom_pixel(&map, 300, 232))) return;

    // On the W1 map the player icon starts above the left arrow. Move onto the first course
    // node before sending A. Keep the decision across the skipped fast-forward frames.
    unsigned red = 0;
    for (unsigned y = 96; y < 123; y += 2) for (unsigned x = 14; x < 44; x += 2) {
        u32 color = bottom_pixel(&map, x, y);
        red += PR(color) > 150 && PG(color) < 105 && PB(color) < 85;
    }
    boot_right_until = red > 5 ? sched_now_ns() + 600000000ull : 0;
}

int msr_coop_fast_boot(void) {
    static unsigned vblanks;
    if (!msr_coop_boot_pending()) {
        if (vblanks) { msr_draw_this_frame = 1; vblanks = 0; }
        return 0;
    }
    msr_draw_this_frame = (++vblanks % 12) == 0;
    return 1;
}

static int in_heap(u32 addr) { return addr >= 0x14000000 && addr <= 0x17fffe00; }

int msr_coop_has_players(void) {
    return luigi && player_scene == msr_scene_changes;
}

// Players are moved with their action controller's own placement call (vtable slot 2, the
// call note blocks use to carry a bound player). Moves wait for a game thread to run them.
void F_002698A4(Cpu* c);
static struct { u32 actor; float pos[3]; } pending_moves[2];

static void queue_move(u32 actor, float x, float y, float z) {
    for (unsigned i = 0; i < 2; i++)
        if (!pending_moves[i].actor || pending_moves[i].actor == actor) {
            pending_moves[i].actor = actor;
            pending_moves[i].pos[0] = x; pending_moves[i].pos[1] = y; pending_moves[i].pos[2] = z;
            return;
        }
}

static void run_moves(Cpu* cpu) {
    for (unsigned i = 0; i < 2; i++) {
        u32 actor = pending_moves[i].actor;
        if (!actor) continue;
        pending_moves[i].actor = 0;
        u32 controller = rd32(actor + 0x94);
        if (!msr_coop_has_players() || (actor != mario && actor != luigi) || !in_heap(controller)) continue;
        Cpu saved = *cpu;
        u32 sp = (cpu->r[13] - 0x200u) & ~7u;
        memcpy(g_mem + sp, pending_moves[i].pos, 12);
        cpu->r[13] = sp;
        cpu->r[0] = controller;
        cpu->r[1] = sp;
        F_002698A4(cpu);
        *cpu = saved;
    }
}

// Pipes: when a pipe takes one player in, bring the other one along as in 3D World. The rider is
// carried to the exit pipe (a jump of hundreds of units), pops out and lands; the other player is
// then put down beside the rider.
enum { PIPE_BIND_RETURN = 0x2f5868 };
static u32 pipe_rider;
static float pipe_from[3], pipe_last_y, pipe_arrival_y;
static int pipe_moved;
static u64 pipe_since, pipe_arrived, pipe_still, pipe_sampled;

static int player_position(u32 actor, float pos[3]) {
    u32 pose = rd32(actor + 0x14);
    if (!in_heap(pose)) return 0;
    memcpy(pos, g_mem + pose + 4, 12);
    return 1;
}

static void pipe_entered(u32 actor) {
    if (!player_position(actor, pipe_from)) return;
    pipe_rider = actor;
    pipe_since = sched_now_ns();
    pipe_arrived = pipe_still = 0;
    msr_receipt("2P test: %s entered a pipe", actor == luigi ? "Luigi" : "Mario");
}

static void pipe_follow(void) {
    if (!pipe_rider) return;
    u64 now = sched_now_ns();
    float pos[3];
    if (!player_position(pipe_rider, pos) || now - pipe_since > 20000000000ull) { pipe_rider = 0; return; }
    if (!pipe_arrived) {
        float dx = pos[0] - pipe_from[0], dy = pos[1] - pipe_from[1], dz = pos[2] - pipe_from[2];
        if (dx * dx + dy * dy + dz * dz < 500.0f * 500.0f) return;
        pipe_arrived = pipe_sampled = now;
        pipe_last_y = pipe_arrival_y = pos[1];
        pipe_moved = 0;
        return;
    }
    // Wait until the rider is out of the exit pipe: standing still for 0.3 s, at most 3 s.
    // This runs for both players' input, so sample once a frame.
    if (now - pipe_sampled < 15000000ull) return;
    pipe_sampled = now;
    float dy = pos[1] - pipe_last_y;
    pipe_last_y = pos[1];
    if (!pipe_moved) {
        if (pos[1] - pipe_arrival_y > 50.0f || pipe_arrival_y - pos[1] > 50.0f) pipe_moved = 1;
        else if (now - pipe_arrived < 3000000000ull) return;
    }
    if (dy > 0.5f || dy < -0.5f) pipe_still = 0;
    else if (!pipe_still) pipe_still = now;
    if ((!pipe_still || now - pipe_still < 300000000ull) && now - pipe_arrived < 6000000000ull) return;
    u32 other = pipe_rider == mario ? luigi : mario;
    queue_move(other, pos[0] + 70.0f, pos[1] + 100.0f, pos[2]);
    msr_receipt("2P test: %s brought out of the pipe beside %s at %.0f %.0f %.0f", other == luigi ? "Luigi" : "Mario",
                pipe_rider == luigi ? "Luigi" : "Mario", pos[0], pos[1], pos[2]);
    pipe_rider = 0;
}

void msr_coop_player_stick(Cpu* cpu, u32 input, u32* x, u32* y) {
    if (!msr_coop_has_players()) return;
    pipe_follow();
    run_moves(cpu);
    if (input != rd32(luigi + PLAYER_INPUT)) return;
    float lx = msr_luigi_circle_x / 156.f, ly = msr_luigi_circle_y / 156.f;
    memcpy(x, &lx, sizeof lx);
    memcpy(y, &ly, sizeof ly);
}

u32 msr_coop_tree_directions(Cpu* cpu, u32 buttons) {
    if (cpu != luigi_tree_input) return buttons;
    buttons &= ~0x00f00000u;
    if (msr_luigi_circle_y > 75) buttons |= 0x100000;
    if (msr_luigi_circle_y < -75) buttons |= 0x200000;
    if (msr_luigi_circle_x < -75) buttons |= 0x400000;
    if (msr_luigi_circle_x > 75) buttons |= 0x800000;
    return buttons;
}

static u32 tree_contact_player(u32 sender) {
    if (!msr_coop_has_players() || !in_heap(sender)) return 0;
    u32 actor = rd32(sender + HIT_SENSOR_ACTOR);
    if (actor != mario && actor != luigi) return 0;
    return rd32(actor) == PLAYER_VTABLE ? actor : 0;
}

u32 msr_coop_tree_player(u32 fallback, u32 sender) {
    u32 actor = tree_contact_player(sender);
    return actor ? actor : fallback;
}

// Objects that take over the player (trees, note blocks, pipes) bind the action controller of
// player one through one helper. Bind the controller of the player whose sensor sent the message.
u32 msr_coop_bind_player(u32 fallback, u32 sender, u32 caller) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return fallback;
    if (caller == PIPE_BIND_RETURN && actor != pipe_rider) pipe_entered(actor);
    if (trace_positions)
        msr_receipt("2P test: %s bound by the object at return address %08X", actor == luigi ? "Luigi" : "Mario", caller);
    return actor;
}

// Note blocks: the block's jump component binds one player controller at +0x10 (0x147DDC).
// The other player's controller lives in a second slot here, keyed by the component.
enum { NOTE_SLOT = 0x10, PLAYER_CONTROLLER = 0x94, NOTE_SLOTS = 32 };
void F_001482D0(Cpu* c);
void F_002698A4(Cpu* c);
void F_00265EDC(Cpu* c);
void F_00273000(Cpu* c);
static struct { u32 component, controller; } note_slots[NOTE_SLOTS];
static unsigned note_scene;
static u32 note_previous;

static int player_controller(u32 controller) {
    return controller && msr_coop_has_players() &&
           (controller == rd32(mario + PLAYER_CONTROLLER) || controller == rd32(luigi + PLAYER_CONTROLLER));
}

static u32* note_second(u32 component, int create) {
    if (note_scene != msr_scene_changes) { memset(note_slots, 0, sizeof note_slots); note_scene = msr_scene_changes; }
    for (unsigned i = 0; i < NOTE_SLOTS; i++)
        if (note_slots[i].component == component) return &note_slots[i].controller;
    if (!create) return NULL;
    for (unsigned i = 0; i < NOTE_SLOTS; i++)
        if (!note_slots[i].controller) { note_slots[i].component = component; return &note_slots[i].controller; }
    return NULL;
}

void msr_coop_note_bind_begin(u32 component) {
    note_previous = test_enabled() ? rd32(component + NOTE_SLOT) : 0;
}

void msr_coop_note_bind_end(u32 component) {
    if (!test_enabled()) return;
    u32 bound = rd32(component + NOTE_SLOT), previous = note_previous;
    note_previous = 0;
    u32* second = note_second(component, player_controller(previous) && previous != bound);
    if (!second) return;
    if (*second == bound) *second = 0;   // the second player now holds the first slot
    if (player_controller(previous) && player_controller(bound) && previous != bound) {
        // The new player bound during the first one's bounce: keep the first in the block's slot.
        *second = bound;
        wr32(component + NOTE_SLOT, previous);
        if (trace_positions) msr_receipt("2P test: note block %08X holds both players", component);
    }
}

void msr_coop_note_mirror(Cpu* cpu, u32 component, int step) {
    if (!test_enabled()) return;
    u32* second = note_second(component, 0);
    if (!second || !*second) return;
    if (!player_controller(*second)) { *second = 0; return; }
    Cpu saved = *cpu;
    u32 first = rd32(component + NOTE_SLOT);
    wr32(component + NOTE_SLOT, *second);
    switch (step) {
    case 0:   // launch (r1: the caller's work area)
        cpu->r[0] = component;
        F_001482D0(cpu);
        break;
    case 1:   // follow the block (r1: the position)
        cpu->r[0] = *second;
        F_002698A4(cpu);
        break;
    case 2:   // jump
        cpu->r[0] = *second;
        F_00265EDC(cpu);
        break;
    case 3:   // jump and release the slot
        cpu->r[0] = *second;
        F_00265EDC(cpu);
        *cpu = saved;
        cpu->r[0] = component + NOTE_SLOT;
        cpu->r[1] = 0;
        F_00273000(cpu);
        break;
    }
    *second = rd32(component + NOTE_SLOT);
    wr32(component + NOTE_SLOT, first);
    *cpu = saved;
}

// MSR_COOP_TRACE: messages players send to pipes.
void msr_coop_trace_message(u32 object, u32 message, u32 sender) {
    if (!trace_positions || !msr_coop_has_players()) return;
    u32 actor = tree_contact_player(sender);
    if (actor) msr_receipt("2P test: object %08X message %X from %s", object, message, actor == luigi ? "Luigi" : "Mario");
    else if (in_heap(sender)) msr_receipt("2P test: object %08X message %X from sensor %08X of %08X", object, message, sender, rd32(sender + 0x28));
}

// MSR_COOP_TRACE: the course's note blocks and pipes, logged once the course has started.
static u32 traced_actors[64];
static int traced_kinds[64];
static unsigned traced_count, traced_logged;

void msr_coop_note_actor(int kind, u32 actor) {
    if (!test_enabled() || !trace_positions || !in_heap(actor)) return;
    if (traced_count < 64) { traced_kinds[traced_count] = kind; traced_actors[traced_count++] = actor; }
}

static void log_traced_actors(void) {
    static const char* const names[] = {"note block", "pipe"};
    for (unsigned i = traced_logged; i < traced_count; i++) {
        u32 pos = rd32(traced_actors[i] + 0x14);
        if (in_heap(pos))
            msr_receipt("2P test: %s %08X at %08X %08X %08X", names[traced_kinds[i]], traced_actors[i],
                        rd32(pos + 4), rd32(pos + 8), rd32(pos + 12));
    }
    traced_logged = traced_count;
}


int msr_coop_tree_reject(u32 tree, u32 message, u32 sender) {
    // Only the player attached to this climb state can modify or release its controller.
    if (message != 0x38 && message != 0x3a && message != 0x3b) return 0;
    u32 actor = tree_contact_player(sender);
    if (!actor) return 0;
    u32 climber = rd32(tree + TREE_CLIMBER);
    int rejected = climber && climber != rd32(actor + PLAYER_CLIMB_CONTROLLER);
    if (trace_positions && message == 0x38 && !rejected)
        msr_receipt("2P test: tree grab from %s", actor == luigi ? "Luigi" : "Mario");
    return rejected;
}

u32 msr_coop_tree_size(u32 size) {
    return test_enabled() ? size + TREE_CLIMB_STATE_SIZE : size;
}

void msr_coop_tree_construct(Cpu* cpu, u32 primary, u32 tree) {
    if (!test_enabled() || !primary) return;
    Cpu saved = *cpu;
    cpu->r[0] = primary + TREE_CLIMB_STATE_SIZE;
    cpu->r[1] = tree;
    F_00177D90(cpu);
    *cpu = saved;
}

void msr_coop_tree_start(Cpu* cpu, u32 primary) {
    if (!test_enabled() || !primary) return;
    Cpu saved = *cpu;
    u32 secondary = primary + TREE_CLIMB_STATE_SIZE;
    cpu->r[0] = secondary;
    F_001779E0(cpu);
    *cpu = saved;
    cpu->r[0] = secondary;
    F_001E2DA8(cpu);
    *cpu = saved;
}

u32 msr_coop_tree_slot(u32 primary, u32 sender) {
    return msr_coop_has_players() && tree_contact_player(sender) == luigi
        ? primary + TREE_CLIMB_STATE_SIZE : primary;
}

void msr_coop_tree_update(Cpu* cpu, u32 primary) {
    if (!test_enabled() || !primary) return;
    u32 secondary = primary + TREE_CLIMB_STATE_SIZE;
    Cpu saved = *cpu;
    Cpu* previous = luigi_tree_input;
    luigi_tree_input = cpu;
    cpu->r[0] = secondary;
    F_001E2DB4(cpu);
    luigi_tree_input = previous;
    *cpu = saved;
}

void msr_coop_tree_position(Cpu* cpu, u32 tree) {
    if (!test_enabled()) return;
    u32 primary = rd32(tree + TREE_CLIMB_STATE);
    u32 secondary = primary + TREE_CLIMB_STATE_SIZE;
    if (!primary || !rd32(secondary + TREE_CLIMBER)) return;
    Cpu saved = *cpu;
    cpu->r[0] = secondary;
    F_00177B70(cpu);
    *cpu = saved;
}

static void offset_float(u32 addr, float delta) {
    u32 word = rd32(addr);
    float value;
    memcpy(&value, &word, 4);
    value += delta;
    memcpy(&word, &value, 4);
    wr32(addr, word);
}

void msr_coop_spawn_position(u32 pos) {
    if (!spawning) return;
    offset_float(pos, 145.0f);
    offset_float(pos + 8, 100.0f);
}

// Two players need a second set of character models in the scene resource heap.
u32 msr_coop_scene_heap(u32 size) {
    return test_enabled() ? size + 0x200000u : size;
}

void msr_heap_full(u32 heap, u32 size) {
    u32 head = rd32(heap + 0x70), tail = rd32(heap + 0x74);
    msr_receipt("heap %08X full: %u bytes wanted, %u free (start %08X, size %u)", heap, size,
                tail > head ? tail - head : 0, rd32(heap + 0x18), rd32(heap + 0x1c));
}

void msr_coop_create(Cpu* cpu, u32 primary, u32 scene, u32 heap, u32 spawn, u32 config) {
    if (!test_enabled() || spawning || !in_heap(primary) || rd32(primary) != PLAYER_VTABLE) return;
    if (primary == mario && msr_scene_changes == player_scene) return;
    mario = primary;
    entered_course = 1;
    msr_draw_this_frame = 1;
    luigi = 0;
    player_scene = msr_scene_changes;
    Cpu initial = *cpu;
    u32 regs[3] = {LUIGI_MODELS, rd32(config + 4), LUIGI_VOICE};
    u32 cfg = (initial.r[13] - 0x30u) & ~7u;
    for (unsigned i = 0; i < 3; i++) wr32(cfg + 4 * i, regs[i]);

    msr_receipt("2P test: course player %08X, creating Luigi with the course player constructor", primary);
    spawning = 1;
    cpu->r[13] = cfg;
    cpu->r[0] = 0x15c;
    cpu->r[1] = heap;
    F_002932A8(cpu);
    u32 secondary = cpu->r[0];
    *cpu = initial;
    if (in_heap(secondary) && secondary != primary) {
        cpu->r[13] = cfg;
        cpu->r[0] = secondary;
        cpu->r[1] = scene;
        F_002768A4(cpu);
        *cpu = initial;
        if (rd32(secondary) == PLAYER_VTABLE) {
            cpu->r[13] = cfg;
            cpu->r[0] = secondary;
            cpu->r[1] = spawn;
            cpu->r[2] = cfg;
            F_00131AB4(cpu);
            luigi = secondary;
            u32 manager = rd32(SCENE_MANAGER);
            if (in_heap(manager)) wr32(manager + 0x5c, primary);
            msr_receipt("2P test: Luigi actor %08X initialized (Mario %08X)", luigi, mario);
        }
    }
    if (!luigi) msr_receipt("2P test: the course could not allocate Luigi");
    *cpu = initial;
    spawning = 0;
}

void msr_coop_poll_input(void) {
    if (!test_enabled()) return;
    extern u32 msr_buttons;
    u64 ns = sched_now_ns();
    unsigned second = (unsigned)(ns / 1000000000ull);
    // MSR_COOP_HOLD=from,to,buttons[;...] (with MSR_COOP_TRACE): a test that holds 3DS buttons
    // (hex) from one second to another, menus included.
    const char* hold = trace_positions ? getenv("MSR_COOP_HOLD") : NULL;
    for (unsigned item = 0; hold && *hold && item < 16; item++) {
        unsigned from, to, buttons;
        if (sscanf(hold, "%u,%u,%x", &from, &to, &buttons) == 3 && second >= from && second < to)
            msr_buttons |= buttons;
        hold = strchr(hold, ';');
        if (hold) hold++;
    }
    if (!entered_course) return;
    static unsigned scene_seen;
    if (trace_positions && scene_seen != msr_scene_changes) {
        scene_seen = msr_scene_changes;
        msr_receipt("2P test: scene change %u at %.2fs (Mario %08X, Luigi %08X)", scene_seen, ns / 1e9, mario, luigi);
    }
    if (!trace_positions || !luigi || second == last_second || player_scene != msr_scene_changes) return;
    last_second = second;
    log_traced_actors();
    // MSR_COOP_GOTO=second,x,y,z[,who];... (with MSR_COOP_TRACE): a test that places the players
    // there (who: 1 Mario, 2 Luigi, 3 both, the default).
    static unsigned goto_done;
    const char* go = getenv("MSR_COOP_GOTO");
    for (unsigned item = 0; go && *go && item < 8; item++) {
        unsigned at, who = 3;
        float gx, gy, gz;
        if (sscanf(go, "%u,%f,%f,%f,%u", &at, &gx, &gy, &gz, &who) >= 4 && second >= at && !(goto_done & 1u << item)) {
            goto_done |= 1u << item;
            if (who & 1) queue_move(mario, who == 1 ? gx : gx - 30.0f, gy, gz);
            if (who & 2) queue_move(luigi, who == 2 ? gx : gx + 30.0f, gy, gz);
            msr_receipt("2P test: players %u placed at %.0f %.0f %.0f", who, gx, gy, gz);
        }
        go = strchr(go, ';');
        if (go) go++;
    }
    u32 first_pos = rd32(mario + 0x14), second_pos = rd32(luigi + 0x14);
    if (in_heap(first_pos) && in_heap(second_pos)) {
        msr_receipt("2P test: position at %us Mario %08X %08X %08X, Luigi %08X %08X %08X", second,
                    rd32(first_pos + 4), rd32(first_pos + 8), rd32(first_pos + 12),
                    rd32(second_pos + 4), rd32(second_pos + 8), rd32(second_pos + 12));
    }
}
