// Experimental second player using the USA Rev 1 course's own player constructor.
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
static const u64 boot_timeout = 180000000000ull;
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

int msr_coop_boot_pending(void) {
    return test_enabled() && !entered_course && sched_now_ns() < boot_timeout;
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

void msr_coop_player_stick(u32 input, u32* x, u32* y) {
    if (!msr_coop_has_players() || input != rd32(luigi + PLAYER_INPUT)) return;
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
    if (!entered_course) {
        extern s16 msr_circle_x;
        if (ns < boot_right_until) msr_circle_x = 156;
        else if (ns >= 2200000000ull && ns < boot_timeout && ns % 1800000000ull < 160000000ull) msr_buttons |= 1;
        return;
    }
    unsigned second = (unsigned)(ns / 1000000000ull);
    if (!trace_positions || !luigi || second == last_second || player_scene != msr_scene_changes) return;
    last_second = second;
    u32 first_pos = rd32(mario + 0x14), second_pos = rd32(luigi + 0x14);
    if (in_heap(first_pos) && in_heap(second_pos)) {
        msr_receipt("2P test: position at %us Mario %08X %08X %08X, Luigi %08X %08X %08X", second,
                    rd32(first_pos + 4), rd32(first_pos + 8), rd32(first_pos + 12),
                    rd32(second_pos + 4), rd32(second_pos + 8), rd32(second_pos + 12));
    }
}
