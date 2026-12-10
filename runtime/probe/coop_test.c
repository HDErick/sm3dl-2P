// Experimental second player using the USA Rev 1 course's own player constructor.
#include <math.h>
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
    LUIGI_MODELS = 0x003b9534,   // the player's model table (config word 0), chosen by 0x2605F8
    LUIGI_VOICE = 0x0042f2c0,    // its voice object (config word 2), chosen by 0x260618
    MARIO_MODELS = 0x003b94c4,
    MARIO_VOICE = 0x003f1c80,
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
// One course run: a scene, or the same scene again after a miss (the restart makes the course's
// actors again, the player at the same address).
static unsigned course_runs;
#define COURSE_ID (msr_scene_changes * 64u + course_runs)
static unsigned player_scene;
extern int msr_draw_this_frame;

// MSR_COOP_ENTER_W1_1 (with MSR_COOP_TRACE): scripted tests press through the menus into
// World 1-1 as the launcher once did (A presses, the map's first node), fast-forwarding the boot.
static int auto_enter;
static const u64 boot_timeout = 180000000000ull;

static int test_enabled(void) {
    if (enabled < 0) {
        const char* mode = getenv("MSR_COOP_W1_1");
        enabled = mode && !strcmp(mode, "1");
        trace_positions = enabled && getenv("MSR_COOP_TRACE") != NULL;
        auto_enter = trace_positions && getenv("MSR_COOP_ENTER_W1_1") != NULL;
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
    return test_enabled() && auto_enter && !entered_course && sched_now_ns() < boot_timeout;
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

// Player one is whoever the save has selected (Luigi once he is unlocked and picked on the world
// map); player two is the other brother. "mario" and "luigi" below are player one and player two.
static int p1_is_luigi;
static const char* player_name(u32 actor) { return (actor == luigi) != p1_is_luigi ? "Luigi" : "Mario"; }

int msr_coop_has_players(void) {
    return luigi && player_scene == COURSE_ID;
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
    msr_receipt("2P test: %s entered a pipe", player_name(actor));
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
    msr_receipt("2P test: %s brought out of the pipe beside %s at %.0f %.0f %.0f", player_name(other),
                player_name(pipe_rider), pos[0], pos[1], pos[2]);
    pipe_rider = 0;
}

// The camera follows the player in the lead, as in Super Mario 3D World. The game's camera asks
// the scene for player one (0x189158) in three places: its target update (0x2CFBB4: the position
// it follows and the player's state), the CameraArea lookup (0x180A08) and the CameraWaveArea
// lookup (0x159CB4). Those reads get the leader; everything else still gets Mario.
// The lead is measured along the camera's own horizontal view direction (into the screen), from
// its position and look-at point each course frame (0x140408), and changes hands only past a
// margin. A player left far behind (or falling far below) is put down beside the leader, on the
// last spot where the leader stood still.
enum { LEAD_MARGIN = 400, LOST_DISTANCE = 1800, LOST_DROP = 1200 };   // lost: past FRAME_MAX
static u32 camera_leader;               // the actor the camera follows (0: player one)
static unsigned leader_scene;
static float view_x, view_z = -1.0f;    // the camera's horizontal view direction
static float safe_spot[3], safe_last_y;
static int safe_valid, safe_frames;
static u64 lost_since, caught_up_at;

// MSR_COOP_CAMERA: "both" (the default) frames both players, "leader" follows the leader alone,
// "mario" leaves the game's camera on Mario.
static int camera_mode(void) {   // 0 mario, 1 leader, 2 both
    static int mode = -1;
    if (mode < 0) {
        const char* e = getenv("MSR_COOP_CAMERA");
        mode = e && !strcmp(e, "mario") ? 0 : e && !strcmp(e, "leader") ? 1 : 2;
    }
    return mode;
}
static int camera_follows_leader(void) { return camera_mode() != 0; }

// Both players in frame, as in Super Mario 3D World: the camera's frame data (0x140408 r1, rebuilt
// by the game every frame: +0x34 the position, +0x40 the look-at point) is moved from the leader to
// the point halfway between the players, and pulled back along its own line of sight far enough
// for both to fit. Past FRAME_FULL apart it gives way, by FRAME_MAX, to the leader alone (the
// leader then changes hands as before, and a player left far behind is brought to the leader).
// Both eased, so changes never jump.
enum { FRAME_FULL = 1100, FRAME_MAX = 1550, FRAME_EDGE = 220, FRAME_BACK_MAX = 1800 };
static float frame_shift[3], frame_back;
static unsigned frame_scene = ~0u;

static float frame_weight(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (d <= FRAME_FULL) return 1.0f;
    if (d >= FRAME_MAX) return 0.0f;
    return (FRAME_MAX - d) / (float)(FRAME_MAX - FRAME_FULL);
}

static void frame_both(u32 cam, int on) {
    if (frame_scene != COURSE_ID) { frame_scene = COURSE_ID; memset(frame_shift, 0, sizeof frame_shift); frame_back = 0; }
    if (cam < 0x08000000u || cam >= 0x18000000u - 0x60u) return;
    float p[3], t[3];
    memcpy(p, g_mem + cam + 0x34, 12);
    memcpy(t, g_mem + cam + 0x40, 12);
    float vx = t[0] - p[0], vy = t[1] - p[1], vz = t[2] - p[2], dist = sqrtf(vx * vx + vy * vy + vz * vz);
    if (!(dist > 1.0f)) return;
    vx /= dist; vy /= dist; vz /= dist;
    float want[3] = {0, 0, 0}, want_back = 0;
    float mp[3], lp[3];
    if (on && player_position(mario, mp) && player_position(luigi, lp)) {
        float* lead = camera_leader == luigi ? lp : mp;
        float w = frame_weight(mp, lp);
        for (int k = 0; k < 3; k++) want[k] = ((mp[k] + lp[k]) * 0.5f - lead[k]) * w;
        // The players' spread across the screen (sideways and up) and along the line of sight.
        float sx = lp[0] - mp[0], sy = lp[1] - mp[1], sz = lp[2] - mp[2];
        float along = sx * vx + sy * vy + sz * vz;
        float hx = -vz, hz = vx, hl = sqrtf(hx * hx + hz * hz);
        float across = hl > 0.01f ? fabsf((sx * hx + sz * hz) / hl) : 0.0f;
        float rest_x = sx - along * vx - (hl > 0.01f ? (sx * hx + sz * hz) / hl * hx / hl : 0.0f);
        float rest_y = sy - along * vy, rest_z = sz - along * vz - (hl > 0.01f ? (sx * hx + sz * hz) / hl * hz / hl : 0.0f);
        float up = sqrtf(rest_x * rest_x + rest_y * rest_y + rest_z * rest_z);
        // About 60 degrees across the top screen (wider with widescreen) and 36 up.
        float need = (across * 0.5f + FRAME_EDGE) / 0.58f;
        float need_up = (up * 0.5f + FRAME_EDGE) / 0.33f;
        float need_along = fabsf(along) * 0.5f + 2.0f * FRAME_EDGE;
        if (need_up > need) need = need_up;
        if (need_along > need) need = need_along;
        want_back = need > dist ? (need - dist) * w : 0.0f;
        if (want_back > FRAME_BACK_MAX) want_back = FRAME_BACK_MAX;
    }
    const float ease = 0.12f;
    for (int k = 0; k < 3; k++) frame_shift[k] += (want[k] - frame_shift[k]) * ease;
    frame_back += (want_back - frame_back) * ease;
    if (fabsf(frame_shift[0]) + fabsf(frame_shift[1]) + fabsf(frame_shift[2]) < 0.5f && frame_back < 0.5f) return;
    for (int k = 0; k < 3; k++) { t[k] += frame_shift[k]; p[k] += frame_shift[k]; }
    p[0] -= vx * frame_back; p[1] -= vy * frame_back; p[2] -= vz * frame_back;
    memcpy(g_mem + cam + 0x34, p, 12);
    memcpy(g_mem + cam + 0x40, t, 12);
}


static u32 standing_player(Cpu* cpu, u32 player);
static int all_down(void);

static int leader_frame(u32 cam);

static int demo_playing(void);

void msr_coop_camera_frame(u32 cam) {
    if (!test_enabled() || !camera_follows_leader() || demo_playing()) return;   // an intro has its own
    int both = leader_frame(cam);
    if (camera_mode() == 2) frame_both(cam, both);
}

// Returns whether both players are up and may be framed together.
static int leader_frame(u32 cam) {
    if (!msr_coop_has_players() || leader_scene != COURSE_ID) {
        camera_leader = 0;
        leader_scene = COURSE_ID;
        safe_valid = 0;
        lost_since = 0;
        if (!msr_coop_has_players()) return 0;
    }
    if (cam >= 0x08000000u && cam < 0x18000000u - 0x60u) {
        float p[3], t[3];
        memcpy(p, g_mem + cam + 0x34, 12);
        memcpy(t, g_mem + cam + 0x40, 12);
        float dx = t[0] - p[0], dz = t[2] - p[2], h = sqrtf(dx * dx + dz * dz);
        if (h > 1.0f) { view_x = dx / h; view_z = dz / h; }   // top-down shots keep the last one
    }
    float mp[3], lp[3];
    if (!player_position(mario, mp) || !player_position(luigi, lp)) return 0;
    if (!camera_leader) camera_leader = mario;
    if (all_down()) {   // the miss sequence and the restart: the game's own camera on player one
        camera_leader = mario;
        lost_since = 0;
        return 0;
    }
    if (standing_player(NULL, mario) != mario || standing_player(NULL, luigi) != luigi) {
        u32 up = standing_player(NULL, mario) != mario ? luigi : mario;
        if (camera_leader != up && trace_positions) msr_receipt("2P test: the camera follows %s (the other is down) at %.2fs", player_name(up), sched_now_ns() / 1e9);
        camera_leader = up;
        lost_since = 0;
        return 0;
    }
    float mario_ahead = mp[0] * view_x + mp[2] * view_z, luigi_ahead = lp[0] * view_x + lp[2] * view_z;
    // While both are framed together the leader stays (its change would swing the game's camera).
    int framed = camera_mode() == 2 && frame_weight(mp, lp) > 0.0f;
    if (!pipe_rider && !framed) {   // a pipe ride settles the players first (pipe_follow)
        u32 next = camera_leader;
        if (camera_leader == mario && luigi_ahead > mario_ahead + LEAD_MARGIN) next = luigi;
        if (camera_leader == luigi && mario_ahead > luigi_ahead + LEAD_MARGIN) next = mario;
        if (next != camera_leader) {
            camera_leader = next;
            safe_valid = 0;
            safe_frames = 0;
            if (trace_positions) msr_receipt("2P test: the camera follows %s at %.2fs", player_name(next), sched_now_ns() / 1e9);
        }
    }

    // The leader's last still spot: the same height for a third of a second (on the ground).
    float* lead = camera_leader == luigi ? lp : mp;
    float* trail = camera_leader == luigi ? mp : lp;
    if (fabsf(lead[1] - safe_last_y) < 0.5f) {
        if (++safe_frames >= 10) { memcpy(safe_spot, lead, 12); safe_valid = 1; }
    } else safe_frames = 0;
    safe_last_y = lead[1];

    // The other player, lost: too far from the leader, or fallen far below, for 0.75 s.
    u64 now = sched_now_ns();
    float dx = trail[0] - lead[0], dz = trail[2] - lead[2];
    int lost = !pipe_rider && (dx * dx + dz * dz > (float)LOST_DISTANCE * LOST_DISTANCE || lead[1] - trail[1] > LOST_DROP);
    if (!lost) { lost_since = 0; return !pipe_rider; }
    if (!lost_since) lost_since = now;
    if (now - lost_since < 750000000ull || !safe_valid || now - caught_up_at < 3000000000ull) return 0;
    u32 other = camera_leader == luigi ? mario : luigi;
    queue_move(other, safe_spot[0] + 70.0f, safe_spot[1] + 100.0f, safe_spot[2]);
    caught_up_at = now;
    lost_since = 0;
    msr_receipt("2P: %s brought beside %s at %.0f %.0f %.0f", player_name(other), player_name(camera_leader),
                safe_spot[0], safe_spot[1], safe_spot[2]);
    return 0;
}

// A player's current state (its state machine's nerve, as 0x173F34 reads it for the scene's
// queries through the player's +0x98 interface).
static u32 player_state(u32 actor) {
    u32 st = rd32(actor + 0x98);
    if (!in_heap(st)) return 0;
    u32 keeper = rd32(st + 8);
    if (!in_heap(keeper) || !in_heap(rd32(keeper))) return 0;
    return rd32(rd32(keeper) + 4);
}

static void trace_states(void) {
    static u32 last[2];
    if (!trace_positions || !msr_coop_has_players()) return;
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario, state = player_state(actor);
        if (state == last[i]) continue;
        last[i] = state;
        msr_receipt("2P test: player %d state %08X (vtable %08X) at %.2fs", i + 1, state, state ? rd32(state) : 0, sched_now_ns() / 1e9);
    }
}

// Shared lives. A player who dies while the other one is still up is only down: the scene, which
// watches player one through the player-one getter (0x189158), is shown the player still up, so
// no "Too Bad" plays; after REVIVE_NS the one who is down comes back beside the other. Both down:
// the game's own miss sequence. A player is dead as the scene itself judges player one: through
// the player's +0x98 interface, slot 0x04 (0x32B6AC, a count past 90) or slot 0x10 (0x26EAD0, the
// current state a kind of the death states, pits and the rest). A DeathArea entered by player two
// is caught at the area check too (msr_coop_death_area).
enum { WAIT_STATE_VT = 0x3CC450, DEATH_QUERY = 0x26EAD0 };
#define REVIVE_NS 10000000000ull
static u32 wait_state[2];        // each player's standing state object, to come back in
static int down[2];
static u64 down_at[2];
static int both_down;
static unsigned deaths_scene;
static int area_death[2];        // set by the DeathArea check
static int deaths_armed;         // both players seen standing in this course run
static u32 judged_state[2];      // the state last judged, and the verdict
static int judged_dead[2];

// Called with the guest CPU only when a player's state changes (the getter is hot).
static int player_dead(Cpu* cpu, u32 actor) {
    int i = actor == luigi;
    u32 st = rd32(actor + 0x98);
    if (!in_heap(st)) return 0;
    u32 counter = rd32(st + 0x10);
    if (in_heap(counter) && rd32(counter + 4) > 0x5A) return 1;
    u32 state = player_state(actor);
    if (!in_heap(state)) return 0;
    if (state != judged_state[i] && cpu) {
        Cpu saved = *cpu;
        cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
        cpu->r[14] = 0;
        cpu->r[0] = st;
        msr_call_indirect(cpu, DEATH_QUERY);
        judged_dead[i] = cpu->r[0] != 0;
        *cpu = saved;
        judged_state[i] = state;
    }
    return state == judged_state[i] && judged_dead[i];
}

static int all_down(void) {
    return msr_coop_has_players() && deaths_scene == COURSE_ID && deaths_armed &&
           (both_down || ((down[0] || player_dead(NULL, mario)) && (down[1] || player_dead(NULL, luigi))));
}

// The player who should stand in for player one: the other one, while only one is down.
static u32 standing_player(Cpu* cpu, u32 player) {
    if (both_down || !deaths_armed || !msr_coop_has_players() || deaths_scene != COURSE_ID) return player;
    // Checked as it happens too: the scene looks at player one in the very frame of a death.
    int first_down = down[0] || player_dead(cpu, mario), second_down = down[1] || player_dead(cpu, luigi);
    if (player == mario && first_down && !second_down) return luigi;
    if (player == luigi && second_down && !first_down) return mario;
    return player;
}

// Put a player back in a state. The player's state machine ([+0x98]+8) points at the current
// state's own part (the state object +0xC, whose +4 points back at the state).
static void set_player_state(Cpu* cpu, u32 actor, u32 state) {
    (void)cpu;
    u32 st = rd32(actor + 0x98);
    if (!in_heap(st) || !in_heap(rd32(st + 8)) || !in_heap(state)) return;
    u32 machine = rd32(st + 8);
    wr32(machine + 4, state + 0xC);   // the next state: the machine changes over on its next step
}

// Back as Super Mario (or Super Luigi), as after a miss. The player's data block ([+0x74]) keeps
// the form at +0x194 (0 big, 1 small) and +0x198, inside the form object at +0x188 (vtable
// 0x3D0940); the object at +0x1B4 (vtable 0x3CD9A8) sets its byte +0x10 when a hit finds the
// player small, and the state machine moves to the death state for as long as it stays set
// (0x18144C, 0x2D2ACC, 0x32B6E8). The model holder (vtable 0x3CD9BC, in the actor) shows the form:
// its slot 0 (0x182704) changes over to the form pointed at by r1.
enum { FORM_VT = 0x3D0940, DEAD_FLAG_VT = 0x3CD9A8, MODEL_HOLDER_VT = 0x3CD9BC, MODEL_CHANGE = 0x182704 };
static void make_big(Cpu* cpu, u32 actor) {
    u32 data = rd32(actor + 0x74);
    if (!in_heap(data) || rd32(data + 0x188) != FORM_VT || rd32(data + 0x1B4) != DEAD_FLAG_VT) return;
    wr32(data + 0x194, 0);
    wr32(data + 0x198, 0);
    g_mem[data + 0x1B4 + 0x10] = 0;
    for (u32 o = 0x400; o < 0x700; o += 4) {
        u32 holder = actor + o;
        if (rd32(holder) != MODEL_HOLDER_VT) continue;
        if (rd32(holder + 0x2C) != 0) {
            Cpu saved = *cpu;
            cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
            cpu->r[14] = 0;
            cpu->r[0] = holder;
            cpu->r[1] = data + 0x194;
            msr_call_indirect(cpu, MODEL_CHANGE);
            *cpu = saved;
        }
        break;
    }
}

// A life lost while the other player is still up: the game's own counter (0x138C38: the game
// data's lives, 0 to 1110) and the bottom screen's lives display (0x136810, as after a 1-up).
// With both down the game's miss sequence takes the life itself.
static void lose_life(Cpu* cpu) {
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    msr_call_indirect(cpu, 0x138C38u);
    *cpu = saved;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    msr_call_indirect(cpu, 0x136810u);
    *cpu = saved;
}

// Star (Super Star) of a player who goes down: each player has a star part (vtable 0x3CFCBC; its
// +8 is the player's [data +0x18]); its frame 0x19F674 counts the star down at +0x1C (on while
// +0x19), stops the star music on the count 15 (0x19F698, if +0x18) and ends the star at 0. The
// game stops it at once only for its own miss (the player's state 6); a co-op player who is down
// never gets there, so the music went on. Down, the count is cut to 15: the music stops then, and
// the star ends as it would.
enum { STAR_VT = 0x3CFCBC, STAR_MUSIC_STOP_COUNT = 15 };
static u32 star_part[2], star_missed[2];
static unsigned star_scene = ~0u;

static u32 star_of(int i) {
    u32 actor = i ? luigi : mario, data = in_heap(actor) ? rd32(actor + 0x74) : 0;
    if (!in_heap(data)) return 0;
    u32 key = rd32(data + 0x18);
    if (star_scene != COURSE_ID) { memset(star_part, 0, sizeof star_part); memset(star_missed, 0, sizeof star_missed); star_scene = COURSE_ID; }
    u32 c = star_part[i];
    if (c && rd32(c) == STAR_VT && rd32(c + 8) == key) return c;
    star_part[i] = 0;
    if (star_missed[i] == key) return 0;   // looked for in this scene: not again every frame
    for (u32 a = 0x14000000u; a < 0x18000000u - 0x20u; a += 4)
        if (rd32(a) == STAR_VT && rd32(a + 8) == key) { star_part[i] = a; break; }
    if (!star_part[i]) star_missed[i] = key;
    return star_part[i];
}

static void star_end(int i) {
    u32 c = star_of(i);
    if (!c || !g_mem[c + 0x19]) return;
    s32 count = (s32)rd32(c + 0x1C);
    if (count <= STAR_MUSIC_STOP_COUNT) return;
    wr32(c + 0x1C, STAR_MUSIC_STOP_COUNT);
    msr_receipt("2P: %s's star ends (down)", player_name(i ? luigi : mario));
}

static void deaths_frame(Cpu* cpu) {
    static u64 last;
    u64 now = sched_now_ns();
    if (now - last < 10000000ull) return;   // once a frame (the stick hook runs once per player)
    last = now;
    if (deaths_scene != COURSE_ID) {
        deaths_scene = COURSE_ID;
        deaths_armed = 0;
        memset(down, 0, sizeof down);
        memset(wait_state, 0, sizeof wait_state);
        memset(area_death, 0, sizeof area_death);
        both_down = 0;
    }
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario, s = player_state(actor);
        if (in_heap(s) && rd32(s) == WAIT_STATE_VT) wait_state[i] = s;
    }
    if (!deaths_armed) {
        deaths_armed = wait_state[0] && wait_state[1];
        memset(area_death, 0, sizeof area_death);
        return;
    }
    if (both_down) return;   // the game's own miss sequence, then the course made again
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario;
        if (down[i] || !(player_dead(cpu, actor) || area_death[i])) { area_death[i] = 0; continue; }
        area_death[i] = 0;
        down[i] = 1;
        down_at[i] = now;
        both_down = down[!i];
        if (!both_down) { lose_life(cpu); star_end(i); }
        msr_receipt("2P: %s is down at %.2fs%s", player_name(actor), now / 1e9, both_down ? " (both down)" : "");
    }
    if (both_down) return;
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario, other = i ? mario : luigi;
        if (down[i]) star_end(i);   // again while down (it does nothing once the star is past 15)
        if (!down[i] || now - down_at[i] < REVIVE_NS) continue;
        float p[3];
        if (!player_position(other, p)) continue;
        make_big(cpu, actor);
        if (wait_state[i] && player_state(actor) != wait_state[i]) set_player_state(cpu, actor, wait_state[i]);
        queue_move(actor, p[0] + 70.0f, p[1] + 100.0f, p[2]);
        down[i] = 0;
        msr_receipt("2P: %s is back beside %s at %.2fs", player_name(actor), player_name(other), now / 1e9);
    }
}

// Separate voices. The player voices (SePv..., player PLAYER_VOICE) all name Mario's voice bank
// (BANK_PLAYER_VOICE_MR, 0x3000000). Playing as Luigi, the game's switch 0x25DCC0 loads Luigi's bank
// (0x3000001) instead, through the sound heaps at [manager +0x14] (vtable 0x3D0E78, its load
// 0x1DF520: bank id, -1), and installs Luigi's start info (0x41E270) at the heaps' +0x18 and at
// [manager +0x28] +0x14, where Mario's (0x3E2700) is otherwise; its method 0x3448C8 sends the
// sounds of the banks in its table 0x3A88CC to Luigi's ones as they start. Its own voice function,
// [[manager +4] +0x20], tells which brother the game plays as (0x2F5470 Luigi, 0x2D2A3C Mario).
// In a course both banks are loaded and Luigi's start info installed; it then acts only for the
// player who is Luigi: a sound's request (r1 of 0x3448C8) points 0xD00 past its owner's sound
// keeper (the player actor's +0x5C0 or, for the actor made second, +0x5AC).
enum { VOICE_BANK_MARIO = 0x3000000, VOICE_BANK_LUIGI = 0x3000001, LUIGI_START_INFO = 0x41E270,
       MARIO_START_INFO = 0x3E2700, BANK_LOAD = 0x1DF520, LUIGI_VOICE_FN = 0x2F5470 };
static u32 voice_manager;
static unsigned voice_scene = ~0u;
static int voice_ready;   // both banks loaded and Luigi's start info ours

static int game_plays_luigi(void) {
    u32 voice = voice_manager ? rd32(voice_manager + 4) : 0;
    return in_heap(voice) && rd32(voice + 0x20) == LUIGI_VOICE_FN;
}

// The sound players' limits: PLAYER_VOICE (all the player voices) plays one sound at a time, so a
// brother's voice cut off the other's ("only one of them" when both jumped). Four in co-op. The
// players are an array in the heap, 0x48 bytes each, made at boot, whose limits are the archive's
// (VOICE_LIMITS, player 0x4000000 on): found once by those limits, checked again each course.
enum { PLAYER_ENTRY = 0x48, VOICE_SOUNDS = 4 };
static const u32 VOICE_LIMITS[15] = {1, 6, 4, 12, 2, 10, 4, 4, 4, 4, 2, 1, 4, 8, 5};
static u32 voice_limit_at;   // PLAYER_VOICE's limit

static int voice_limits_at(u32 a) {
    u32 first = rd32(a);
    if (first != 1 && first != VOICE_SOUNDS) return 0;
    for (int k = 1; k < 15; k++)
        if (rd32(a + k * PLAYER_ENTRY) != VOICE_LIMITS[k]) return 0;
    return 1;
}

static void voice_limit_raise(void) {
    if (!voice_limit_at || !voice_limits_at(voice_limit_at)) {
        voice_limit_at = 0;
        for (u32 a = 0x14000000u; a < 0x18000000u - 15 * PLAYER_ENTRY; a += 4)
            if (rd32(a) == 1 && voice_limits_at(a)) { voice_limit_at = a; break; }
        if (!voice_limit_at) { msr_receipt("2P: voice player not found; one voice at a time"); return; }
    }
    if (rd32(voice_limit_at) != VOICE_SOUNDS) {
        wr32(voice_limit_at, VOICE_SOUNDS);
        msr_receipt("2P: voice player plays %d voices at a time (limit at %08X)", VOICE_SOUNDS, voice_limit_at);
    }
}

static void voice_frame(Cpu* cpu) {
    if (voice_scene == COURSE_ID) {
        if (voice_ready) {   // the game may put its own back (a character switch)
            u32 heaps = rd32(voice_manager + 0x14), player = rd32(voice_manager + 0x28);
            if (rd32(heaps + 0x18) != LUIGI_START_INFO || rd32(player + 0x14) != LUIGI_START_INFO) voice_scene = ~0u;
        }
        return;
    }
    voice_scene = COURSE_ID;
    voice_ready = 0;
    void F_00268E5C(Cpu* c);
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    F_00268E5C(cpu);
    voice_manager = cpu->r[0];
    *cpu = saved;
    if (!in_heap(voice_manager)) { voice_manager = 0; return; }
    u32 heaps = rd32(voice_manager + 0x14), player = rd32(voice_manager + 0x28);
    if (!in_heap(heaps) || !in_heap(player) || rd32(heaps) != 0x3D0E78u) return;
    u32 now_info = rd32(heaps + 0x18);
    if (now_info != MARIO_START_INFO && now_info != LUIGI_START_INFO) return;
    int loaded = 1;
    for (int b = 0; b < 2; b++) {   // the game's own load: nothing if the bank is already in
        cpu->r[13] = (saved.r[13] - 0x200u) & ~7u;
        cpu->r[14] = 0;
        cpu->r[0] = heaps;
        cpu->r[1] = b ? VOICE_BANK_LUIGI : VOICE_BANK_MARIO;
        cpu->r[2] = 0xFFFFFFFFu;
        msr_call_indirect(cpu, BANK_LOAD);
        loaded &= cpu->r[0] != 0;
        *cpu = saved;
    }
    if (!loaded) { msr_receipt("2P: no room for both voice banks; both players keep one voice"); return; }
    wr32(heaps + 0x18, LUIGI_START_INFO);
    wr32(player + 0x14, LUIGI_START_INFO);
    voice_ready = 1;
    voice_limit_raise();
    msr_receipt("2P: both voice banks loaded; %s speaks as Luigi", game_plays_luigi() ? "player one" : "player two");
}

static int owns_sound(u32 actor, u32 keeper_part) {
    if (!in_heap(actor)) return 0;
    return rd32(actor + 0x5C0) + 0xD00u == keeper_part || rd32(actor + 0x5AC) + 0xD00u == keeper_part;
}

// Called on the sound thread at 0x3448C8 (Luigi's start info, r1 the sound's request): whether
// the start info goes on as the game's (sending the sound to Luigi's bank).
int msr_coop_voice_start(Cpu* cpu, u32 request) {
    (void)cpu;
    if (!voice_ready || !test_enabled()) return 1;   // the start info the game installed itself
    int luigi_game = game_plays_luigi();
    u32 keeper_part = in_heap(request) ? rd32(request + 0x10) : 0;
    int owner = 0, luigi_voice = luigi_game;
    if (in_heap(keeper_part) && msr_coop_has_players()) {
        if (owns_sound(mario, keeper_part)) owner = 1;        // player one: the game's brother
        else if (owns_sound(luigi, keeper_part)) { owner = 2; luigi_voice = !luigi_game; }   // player two: the other one
    }
    static unsigned logged;
    if (trace_positions && logged < 16) {
        logged++;
        msr_receipt("2P test: sound %08X of %s: %s voice", rd32(request + 0x18),
                    owner ? (owner == 1 ? "player 1" : "player 2") : "no player", luigi_voice ? "Luigi's" : "Mario's");
    }
    return luigi_voice;
}

// The lives icon: the counters write their lives through 0x26C3CC (layout, pane, lives, head),
// "%c@%d" in the picture font: the head ('S' Mario, 'T' Luigi), the cross, the count. Shared lives
// belong to neither brother, and the picture font has no 1-Up mushroom: in co-op the head is a
// space (blank, the layout unchanged). Pre-patch at 0x26C3F4, where r2 is the head.
u32 msr_coop_lives_icon(u32 head) {
    return test_enabled() && (head == 'S' || head == 'T') ? ' ' : head;
}

// Power-up blocks: in co-op a block's power-up comes out twice, the second a moment later from
// the same place, and once it is rising the two move apart across the camera's view, so the
// brothers get one each. Two paths make a block's item appear:
// - the question block's item part (0x146B68, r0 the part: +0xC the block, +0x10 the item type,
//   0x2D0578 the item by type);
// - the item holder of item bricks and roulette blocks (0x186D68, vtable 0x3CDF2C).
// The game's own call is noted; on the game thread, after the delay, the same function runs again
// with the same arguments. Every item's appear (0x2805B0) tells the two items apart for the split.
// Coins, 1-Ups and poison mushrooms come out once.
enum { ITEM_PART_APPEAR = 0x146B68, ITEM_HOLDER_VT = 0x3CDF2C, ITEM_HOLDER_APPEAR = 0x186D68,
       ITEM_FIRST_POWER = 0x0D, ITEM_LAST_POWER = 0x17 };   // KinokoSuper .. SuperStar (0x277F00's names)
#define SECOND_ITEM_DELAY_NS 200000000ull
#define SPLIT_START_NS 150000000ull       // after the second item appears
#define SPLIT_LENGTH_NS 350000000ull
#define SPLIT_SIDE 80.0f                  // each item, across the camera's view
static u32 second_fn, second_a0, second_a1, second_type;
static u64 second_due;
static unsigned second_scene;
static int second_running, first_pending;
static u32 split_item[2];                 // the block's item, then the second one
static float split_done[2], split_dir[2];
static u64 split_from;

static void second_item_note(u32 fn, u32 a0, u32 a1, u32 type) {
    if (second_running || !test_enabled() || !msr_coop_has_players()) return;
    second_fn = fn; second_a0 = a0; second_a1 = a1; second_type = type;
    second_due = sched_now_ns() + SECOND_ITEM_DELAY_NS;
    second_scene = COURSE_ID;
    first_pending = 1;
    split_item[0] = split_item[1] = 0;
}

void msr_coop_item_part(u32 part, u32 arg) {   // 0x146B68
    if (!in_heap(part)) return;
    u32 type = rd32(part + 0x10);
    if (type >= ITEM_FIRST_POWER && type <= ITEM_LAST_POWER) second_item_note(ITEM_PART_APPEAR, part, arg, type);
}

void msr_coop_item_appear(u32 holder) {   // 0x186D68
    if (in_heap(holder) && rd32(holder) == ITEM_HOLDER_VT) second_item_note(ITEM_HOLDER_APPEAR, holder, 0, ~0u);
}

void msr_coop_item_spawned(u32 item) {   // 0x2805B0, every item's appear
    if (!in_heap(item)) return;
    if (second_running) {
        split_item[1] = item;
        split_done[0] = split_done[1] = 0;
        split_from = sched_now_ns() + SPLIT_START_NS;
        split_dir[0] = -view_z;   // the camera's right, on the ground
        split_dir[1] = view_x;
    } else if (first_pending) {
        split_item[0] = item;
        first_pending = 0;
    }
}

// Moves the two items apart: each by its share of SPLIT_SIDE so far (eased), less what it has
// been moved already, so it does not matter how often this runs in a frame.
static void items_split(void) {
    if (!split_item[1]) return;
    u64 now = sched_now_ns();
    if (now < split_from) return;
    float t = (float)(now - split_from) / SPLIT_LENGTH_NS;
    if (t > 1) t = 1;
    float eased = t * t * (3 - 2 * t);
    for (int i = 0; i < 2; i++) {
        u32 item = split_item[i], pose = in_heap(item) ? rd32(item + 0x14) : 0;
        if (!in_heap(pose)) continue;
        float target = (i ? SPLIT_SIDE : -SPLIT_SIDE) * eased, step = target - split_done[i], p[3];
        memcpy(p, g_mem + pose + 4, 12);
        p[0] += split_dir[0] * step;
        p[2] += split_dir[1] * step;
        memcpy(g_mem + pose + 4, p, 12);
        split_done[i] = target;
    }
    if (t >= 1) split_item[0] = split_item[1] = 0;
}

static void items_frame(Cpu* cpu) {
    if (second_scene != COURSE_ID) split_item[0] = split_item[1] = 0;
    items_split();
    first_pending = 0;   // the block's own item appears in the call that noted it
    if (!second_fn) return;
    int still = second_scene == COURSE_ID && in_heap(second_a0) &&
                (second_fn == ITEM_HOLDER_APPEAR ? rd32(second_a0) == ITEM_HOLDER_VT : rd32(second_a0 + 0x10) == second_type);
    if (!still) { second_fn = 0; return; }
    if (sched_now_ns() < second_due) return;
    u32 fn = second_fn;
    second_fn = 0;
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    cpu->r[0] = second_a0;
    cpu->r[1] = second_a1;
    second_running = 1;
    msr_call_indirect(cpu, fn);
    second_running = 0;
    *cpu = saved;
    msr_receipt("2P: second power-up from the block at %.2fs (items %08X %08X)", sched_now_ns() / 1e9, split_item[0], split_item[1]);
}

static int camera_read(u32 caller) {
    return (caller >= 0x2CFBB4u && caller < 0x2CFCA4u) || caller == (0x180A14u | 1) || caller == (0x159CC8u | 1);
}

// Who asks for player one: MSR_COOP_P1LOG=second (with MSR_COOP_TRACE) lists the callers and
// their counts over the second before it. MSR_COOP_P1SWAP=addr,addr,... (return addresses, hex)
// gives those callers Luigi instead.
static u32 p1_callers[96], p1_counts[96];
static unsigned p1_n;

#define P1_POSITION_RETURN 0x27A5CCu   // in 0x27A5C4, player one's position

// The item reserve: picking up a power-up, the item asks 0x2259C8 (through the wrappers
// 0x2CEFA4, 0x2CF398, 0x2CFA0C, 0x2CFA40, 0x2CFD2C) whether it goes to the reserve, which compares
// it with player one's power-up; the item itself then goes to the player who touched it
// (the sender, r5 at each call). While that question runs, player one is the one picking it up.
static u32 item_collector;

u32 msr_coop_player_one(Cpu* cpu, u32 player, u32 sp) {
    if (!test_enabled()) return player;
    if (item_collector && msr_coop_has_players()) return item_collector;
    u32 caller = rd32(sp + 4);
    if (caller == P1_POSITION_RETURN) caller = rd32(sp + 12) | 1;   // odd: who asked for the position
    u32 standing = standing_player(cpu, player);
    if (standing != player) return standing;
    if (camera_leader && camera_leader != player && camera_read(caller) && msr_coop_has_players() &&
        leader_scene == COURSE_ID && (camera_leader == mario || camera_leader == luigi))
        return camera_leader;
    if (!trace_positions) return player;
    unsigned i;
    for (i = 0; i < p1_n && p1_callers[i] != caller; i++) {}
    if (i == p1_n && p1_n < 96) { p1_callers[p1_n] = caller; p1_counts[p1_n++] = 0; }
    if (i < 96) p1_counts[i]++;
    static const char* swap = (const char*)1;
    if (swap == (const char*)1) swap = getenv("MSR_COOP_P1SWAP");
    if (swap && luigi && msr_coop_has_players()) {
        for (const char* p = swap; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL)
            if ((u32)strtoul(p, NULL, 16) == caller) return luigi;
    }
    return player;
}

static void log_player_one_callers(unsigned second) {
    static int at = -1;
    if (at < 0) { const char* e = getenv("MSR_COOP_P1LOG"); at = e ? atoi(e) : 0; }
    if (!at) return;
    if (second == (unsigned)at - 1) { for (unsigned i = 0; i < p1_n; i++) p1_counts[i] = 0; }
    if (second != (unsigned)at) return;
    at = 0;
    char text[2000];
    int n = snprintf(text, sizeof text, "2P test: player one callers over 1 s:");
    for (unsigned i = 0; i < p1_n && n < (int)sizeof text - 24; i++)
        if (p1_counts[i]) n += snprintf(text + n, sizeof text - n, " %08X x%u", p1_callers[i], p1_counts[i]);
    msr_receipt("%s", text);
}

// MSR_COOP_CAMTEST=second (with MSR_COOP_TRACE): a camera test that makes Luigi the scene's
// player one (the getter 0x189158 reads [0x28E680()]+0x5C) from that second on.
static void camera_test(Cpu* cpu) {
    static int on = -1;
    static unsigned from;
    if (on < 0) { const char* e = getenv("MSR_COOP_CAMTEST"); on = trace_positions && e; if (on) from = (unsigned)atoi(e); }
    if (!on || sched_now_ns() / 1000000000ull < from) return;
    void F_0028E680(Cpu* c);
    Cpu saved = *cpu;
    F_0028E680(cpu);
    u32 globals = cpu->r[0];
    *cpu = saved;
    if (!in_heap(globals) || rd32(globals + 0x5c) == luigi) return;
    msr_receipt("2P test: player one %08X -> Luigi %08X at %.2fs", rd32(globals + 0x5c), luigi, sched_now_ns() / 1e9);
    wr32(globals + 0x5c, luigi);
}

// MSR_COOP_SHOT=second,second,... (with MSR_COOP_TRACE): saves the top screen at those seconds
// as coop_<second>.png in MSR_COOP_SHOT_DIR (default: the run's frames folder, probe runs only).
// MSR_COOP_SHOT=second,... (with MSR_COOP_TRACE): both screens saved at those seconds, as
// coop_NNN.png (top) and coop_NNN_bottom.png, in MSR_COOP_SHOT_DIR (or the frames folder).
void msr_coop_top_frame(const u32* bgrx, int screen) {
    extern char msr_frames_dir[512];
    int msr_write_png(const char* path, const u8* rgb, u32 w, u32 h);
    const char* list = trace_positions ? getenv("MSR_COOP_SHOT") : NULL;
    const char* dir = getenv("MSR_COOP_SHOT_DIR");
    if (!dir) dir = msr_frames_dir;
    if (!list || !dir[0] || screen < 0 || screen > 1) return;
    static unsigned last[2] = {~0u, ~0u};
    unsigned second = (unsigned)(sched_now_ns() / 1000000000ull);
    if (second == last[screen]) return;
    unsigned w = screen ? 320 : 400;
    for (const char* p = list; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
        if ((unsigned)atoi(p) != second) continue;
        last[screen] = second;
        static u8 rgb[400 * 240 * 3];
        for (unsigned i = 0; i < w * 240; i++) {
            rgb[3 * i] = (u8)(bgrx[i] >> 16); rgb[3 * i + 1] = (u8)(bgrx[i] >> 8); rgb[3 * i + 2] = (u8)bgrx[i];
        }
        char path[600];
        snprintf(path, sizeof path, screen ? "%s/coop_%03u_bottom.png" : "%s/coop_%03u.png", dir, second);
        msr_write_png(path, rgb, w, 240);
        if (!screen) msr_receipt("2P test: top screen saved at %us (Mario %08X, Luigi %08X)", second, mario, luigi);
        return;
    }
}

void msr_coop_player_stick(Cpu* cpu, u32 input, u32* x, u32* y) {
    if (!msr_coop_has_players()) return;
    trace_states();
    deaths_frame(cpu);
    voice_frame(cpu);
    items_frame(cpu);
    camera_test(cpu);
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

// Tightropes (see generate.py at 0x26DF14): the position the free rope places its bind sensor by.
static float segment_distance_sq(const float p[3], const float a[3], const float b[3]) {
    float ab[3], ap[3], t = 0, len = 0;
    for (int k = 0; k < 3; k++) { ab[k] = b[k] - a[k]; ap[k] = p[k] - a[k]; t += ab[k] * ap[k]; len += ab[k] * ab[k]; }
    t = len > 0 ? t / len : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float d = 0;
    for (int k = 0; k < 3; k++) { float e = ap[k] - ab[k] * t; d += e * e; }
    return d;
}

u32 msr_coop_rope_player_pos(u32 player_one_pos, u32 start, u32 end) {
    if (!test_enabled() || !msr_coop_has_players()) return player_one_pos;
    float a[3], b[3], p[2][3];
    memcpy(a, g_mem + start, 12);
    memcpy(b, g_mem + end, 12);
    if (!player_position(mario, p[0]) || !player_position(luigi, p[1])) return player_one_pos;
    int two = segment_distance_sq(p[1], a, b) < segment_distance_sq(p[0], a, b);
    return two ? rd32(luigi + 0x14) + 4 : player_one_pos;
}

enum { ROPE_LANDING_CHECK_RETURN = 0x2D85CC, ROPE_BIND_RETURN = 0x2D926C, ROPE_SENDER = 0x110 };
u32 msr_coop_rope_toucher(u32 player_one, u32 caller, u32 r7, u32 r4) {
    u32 sender = caller == ROPE_LANDING_CHECK_RETURN ? r7 : caller == ROPE_BIND_RETURN && in_heap(r4) ? rd32(r4 + ROPE_SENDER) : 0;
    u32 actor = sender && test_enabled() ? tree_contact_player(sender) : 0;
    return actor ? actor : player_one;
}

// Player two's power-up, kept like player one's. The game data (0x2913C4) has a 0x60-byte record
// per save file (base +4, current file +8); its byte +6 is player one's form (0x25B390 sets it from
// the course status, 0x25B5C8 resets it). The course status (0x25BB58) holds the form at +4: at a
// course's end 0x257368 copies player one's form there ([[data +0x40]], 0x2708BC; 0x176BE8), a miss
// resets it (0x176B90) and 0x25B608 clears the status (+0x20 then 0: the record counts). A player
// starts with 0x25B784: the status's form while +0x20 is set, else the record's.
// Player two gets the same from these hooks: his own status form and a record per save file,
// written to CoopPlayerTwo.bin in the save folder whenever the game writes GameData.bin (the
// game's file is never changed, so saves from before keep working: a file with no record for
// player two starts him as player one, as before). He gets his start form in a course as player one
// gets his (0x27381C, below), in a castle's or airship's intro from the demo player's init, and on
// the world map from 0x25B784 while his map model is built.
#define P2_SLOTS 8
#define P2_FILE_MAGIC "SM3DLP2F"
enum { GAME_DATA_GET = 0x2913C4, COURSE_STATUS_GET = 0x25BB58, RECORD_SIZE = 0x60 };
extern char msr_save_dir[512];
extern void (*msr_save_written)(void);
int msr_coop_form_override = -1;
int msr_coop_start_form(void) { return msr_coop_form_override; }
static int p2_record[P2_SLOTS];    // -1 none
static int p2_status = -1;         // -1 none
static int p2_loaded;

static u32 guest_call0(Cpu* cpu, u32 fn) {
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    msr_call_indirect(cpu, fn);
    u32 result = cpu->r[0];
    *cpu = saved;
    return result;
}

static void p2_forms_write(void) {
    if (!p2_loaded || !msr_save_dir[0]) return;
    char path[600];
    snprintf(path, sizeof path, "%s/CoopPlayerTwo.bin", msr_save_dir);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    u8 out[8 + P2_SLOTS];
    memcpy(out, P2_FILE_MAGIC, 8);
    for (int k = 0; k < P2_SLOTS; k++) out[8 + k] = p2_record[k] < 0 ? 0xFF : (u8)p2_record[k];
    fwrite(out, 1, sizeof out, f);
    fclose(f);
    msr_receipt("2P: player two's power-ups saved (files %d %d %d)", p2_record[0], p2_record[1], p2_record[2]);
}

static void p2_forms_load(void) {
    if (p2_loaded) return;
    p2_loaded = 1;
    msr_save_written = p2_forms_write;
    for (int k = 0; k < P2_SLOTS; k++) p2_record[k] = -1;
    char path[600];
    snprintf(path, sizeof path, "%s/CoopPlayerTwo.bin", msr_save_dir);
    FILE* f = fopen(path, "rb");
    if (!f) return;
    u8 in[8 + P2_SLOTS];
    if (fread(in, 1, sizeof in, f) == sizeof in && !memcmp(in, P2_FILE_MAGIC, 8))
        for (int k = 0; k < P2_SLOTS; k++) p2_record[k] = in[8 + k] <= 6 ? in[8 + k] : -1;
    fclose(f);
    msr_receipt("2P: player two's power-ups loaded (files %d %d %d)", p2_record[0], p2_record[1], p2_record[2]);
}

static int record_slot(Cpu* cpu, u32 record) {
    u32 gd = guest_call0(cpu, GAME_DATA_GET);
    if (!in_heap(gd) && gd < 0x08000000u) return -1;
    u32 base = rd32(gd + 4);
    if (record < base || (record - base) % RECORD_SIZE) return -1;
    u32 k = (record - base) / RECORD_SIZE;
    return k < P2_SLOTS ? (int)k : -1;
}

static int current_slot(Cpu* cpu) {
    u32 gd = guest_call0(cpu, GAME_DATA_GET);
    if (!in_heap(gd) && gd < 0x08000000u) return -1;
    u32 k = rd32(gd + 8);
    return k < P2_SLOTS ? (int)k : -1;
}

// The form player two starts with (0x25B784's answer for him); -1: as player one.
static int p2_start_form(Cpu* cpu) {
    if (!test_enabled()) return -1;
    p2_forms_load();
    u32 st = guest_call0(cpu, COURSE_STATUS_GET);
    if (in_heap(st) && rd32(st + 0x20) && p2_status >= 0) return p2_status;
    int slot = current_slot(cpu);
    return slot >= 0 ? p2_record[slot] : -1;
}

// Pre-patches: 0x257368 (player one's form to the status), 0x176B90 (a miss), 0x25B608 (status
// cleared), 0x25B390 (r0 the record: the status's form to it), 0x25B5C8 (r0 the record: reset).
void msr_coop_form_event(Cpu* cpu, int what, u32 record) {
    if (!test_enabled()) return;
    p2_forms_load();
    if (what == 0) {
        if (!luigi || player_scene != COURSE_ID) return;
        u32 data = rd32(luigi + 0x74);
        u32 holder = in_heap(data) ? rd32(data + 0x40) : 0;
        int form = down[1] || !in_heap(holder) ? 0 : (int)rd32(holder);
        if (form < 0 || form > 6) form = 6;
        if (form == 6) form = 3;   // as 0x176BE8
        p2_status = form;
        msr_receipt("2P: player two's power-up at the course's end: %d", form);
    } else if (what == 1) {
        p2_status = 0;
    } else if (what == 2) {
        p2_status = -1;
    } else {
        int slot = record_slot(cpu, record);
        if (slot < 0) return;
        if (what == 3 && p2_status >= 0) p2_record[slot] = p2_status == 6 ? 0 : p2_status;
        if (what == 4) p2_record[slot] = 0;
    }
}

// A course gives player one his start form with 0x27381C (r0 the form: [data +0x40]'s 0x1980E0,
// which sets the holder's +4 and asks for the change with +0x10); player two gets his the same way.
void msr_coop_form_apply(Cpu* cpu) {
    if (!test_enabled() || !luigi || player_scene != COURSE_ID) return;
    int form = p2_start_form(cpu);
    u32 data = rd32(luigi + 0x74);
    u32 holder = in_heap(data) ? rd32(data + 0x40) : 0;
    if (form < 0 || !in_heap(holder)) return;
    wr32(holder + 4, (u32)form);
    g_mem[holder + 0x10] = 1;
    msr_receipt("2P: player two starts with power-up %d", form);
}

// The world map (the course select scene, 0x17CB14) shows player one as a course select player
// (0x40 bytes, made by 0x188F18 at scene +0x40), whose init 0x188DA8 builds his model (+8) like a
// player's (0x161C2C, the brother's tables, the form from 0x25B784) and puts it at +0xC. The map is
// a row of courses along x (0x188CC0: the model at the course's index times +0x2C).
// In co-op a second one is made at that init (a copy taken before it, inited with 0x277CE4
// answering for the other brother and 0x25B784 with his form) and only its model is used: every
// frame (the model's control, 0x133E60) it takes player one's model's pose (+0x14: position at +4,
// rotation in degrees at +0x10), MAP_LEFT to the left, and the animations player one's model starts
// (0x27F23C) are started on it too. Before player one's entrance on a world's first visit his model
// is hidden (+0x59 set) and has no animation; player two's waits out of view until then.
enum { MAP_PLAYER_SIZE = 0x40, MAP_PLAYER_INIT = 0x188DA8, START_ACTION = 0x27F23C };
#define MAP_LEFT 90.0f
#define MAP_AWAY 100000.0f
extern int msr_coop_brother_override;   // 0x277CE4's answer while set (below)
static u32 map_one, map_two;
static unsigned map_scene;
static int map_busy;

static u32 map_guest_call(Cpu* cpu, u32 fn, u32 self) {
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    cpu->r[0] = self;
    map_busy = 1;
    msr_call_indirect(cpu, fn);
    map_busy = 0;
    u32 result = cpu->r[0];
    *cpu = saved;
    return result;
}

// Player one's archives (ObjectData/Mario, his forms and their silhouettes) are kept from boot; a
// course loads player two's on demand into its own holder, the last in the holder ring (0x243270
// finds it with 0x29111C and hands it to 0x290B10, r0 the ring: array, capacity, start, count). The
// world map has no holder of that kind, so the search runs past the ring's live entries onto the
// slot after them: null the first time, a freed holder (the last course's) later. While the map's
// player two is made, his archives go into the ring's last holder instead, the map scene's own,
// which goes with the scene (a longer-lived one would keep textures whose video memory the next
// scene reuses).
u32 msr_coop_archive_holder(u32 ring, u32 holder) {   // 0x290B10 entry: r0 the ring, r2 the holder
    if (!map_busy || !in_heap(ring)) return holder;
    u32 array = rd32(ring), capacity = rd32(ring + 4), start = rd32(ring + 8), count = rd32(ring + 12);
    if (!in_heap(array) || !count || !capacity || count > capacity) return holder;
    for (u32 k = 0; k < count; k++)
        if (rd32(array + 4 * ((start + k) % capacity)) == holder) return holder;
    u32 last = rd32(array + 4 * ((start + count - 1) % capacity));
    if (!in_heap(last)) return holder;
    static unsigned told;
    if (told != msr_scene_changes) {
        told = msr_scene_changes;
        msr_receipt("2P: player two's map archives go into the scene's holder %08X (not %08X)", last, holder);
    }
    return last;
}

int msr_coop_map_init(Cpu* cpu, u32 obj) {   // 1: done here
    if (!test_enabled() || map_busy || !in_heap(obj)) return 0;
    u8 fresh[MAP_PLAYER_SIZE];
    memcpy(fresh, g_mem + obj, MAP_PLAYER_SIZE);
    map_guest_call(cpu, MAP_PLAYER_INIT, obj);
    int form = p2_start_form(cpu);
    u32 two = map_guest_call(cpu, 0x2932A8u, MAP_PLAYER_SIZE);
    if (!in_heap(two)) return 1;
    memcpy(g_mem + two, fresh, MAP_PLAYER_SIZE);
    msr_coop_brother_override = !p1_is_luigi;
    msr_coop_form_override = form;
    map_guest_call(cpu, MAP_PLAYER_INIT, two);
    msr_coop_brother_override = -1;
    msr_coop_form_override = -1;
    map_one = obj;
    map_two = two;
    map_scene = msr_scene_changes;
    msr_receipt("2P: world map with both brothers (map players %08X %08X, models %08X %08X, power-up %d)",
                obj, two, rd32(obj + 8), rd32(two + 8), form);
    return 1;
}

static int map_models(u32* one, u32* two) {
    if (!map_two || map_scene != msr_scene_changes) return 0;
    *one = rd32(map_one + 8);
    *two = rd32(map_two + 8);
    return in_heap(*one) && in_heap(*two) && in_heap(rd32(*one + 0x14)) && in_heap(rd32(*two + 0x14));
}

void msr_coop_model_control(Cpu* cpu, u32 model) {   // 0x133E60
    (void)cpu;
    u32 one, two;
    if (map_busy || !map_models(&one, &two) || model != one) return;
    u32 a = rd32(one + 0x14), b = rd32(two + 0x14);
    float p[6];   // the position, then the rotation in degrees
    memcpy(p, g_mem + a + 4, sizeof p);
    p[0] -= MAP_LEFT;
    if (g_mem[one + 0x59]) p[1] -= MAP_AWAY;   // player one not shown yet (until his entrance)
    memcpy(g_mem + b + 4, p, sizeof p);
}

void msr_coop_start_action(Cpu* cpu, u32 actor, u32 name) {   // 0x27F23C
    u32 one, two;
    if (map_busy || !map_models(&one, &two) || actor != one) return;
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    cpu->r[0] = two;
    cpu->r[1] = name;
    map_busy = 1;
    msr_call_indirect(cpu, START_ACTION);
    map_busy = 0;
    *cpu = saved;
    if (trace_positions) msr_receipt("2P test: map action \"%.32s\" at %.2fs", name >= 0x100000u && name < 0x17fffe00u ? (const char*)(g_mem + name) : "?", sched_now_ns() / 1e9);
}

// Course intros. A castle's or airship's start event plays a demo stage whose player is a model
// of its own: DemoPlayer (0x94 bytes, vtable 0x3CA050). Its init (0x15A9D0, r1/r2 the demo's
// placement) reads the five action names into +4 (count +8), sets the placement matrix at +0xC
// (3x4, rows) and builds the model (+0x3C) from the brother's resource tables (0x2605F8 and
// 0x260618 ask 0x277CE4). The demo then calls slot 0 (0x15AD34: the model to the matrix) each
// frame, slot 2 (0x15A86C, r1 the action) for each action and slot 1 (0x15AD00: appear).
// In co-op, a castle intro (DemoCourseStartFortress, DemoCourseStartCastleBig) or an airship intro
// (DemoCourseStartShip, every airship's) gets a second DemoPlayer, a copy of the first made before
// its init and inited with 0x277CE4 answering for the other brother. It gets every call the first one gets, its matrix moved
// beside the first player (castles) or behind him (airships). While a course's start intro plays
// (a demo player whose first action is DemoCourseStart..., from its init to its appear call, slot
// 1, as the course starts; at most INTRO_MAX_NS) the co-op camera leaves the demo's camera alone:
// framing both players pulled the airship intro's camera into the ground. A course makes other
// demo players as it loads (DemoGameOver) that wait unused.
enum { DEMO_PLAYER_VT = 0x3CA050, DEMO_PLAYER_SIZE = 0x94, DEMO_INIT = 0x15A9D0, GAME_NEW = 0x2932A8 };
#define DEMO_BESIDE 85.0f
#define DEMO_BEHIND 130.0f
int msr_coop_brother_override = -1;
static u32 demo_one, demo_two;
static unsigned demo_scene;
static int demo_kind, demo_busy;   // 1 a castle, 2 an airship
#define INTRO_MAX_NS 30000000000ull
static u32 demo_active;
static unsigned demo_active_scene;
static u64 demo_active_since;

static int demo_playing(void) {
    return demo_active && demo_active_scene == msr_scene_changes && sched_now_ns() - demo_active_since < INTRO_MAX_NS;
}

static u32 demo_guest_call(Cpu* cpu, u32 fn, u32 self, u32 arg1, int set_arg1) {
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[14] = 0;
    cpu->r[0] = self;
    if (set_arg1) cpu->r[1] = arg1;
    demo_busy = 1;
    msr_call_indirect(cpu, fn);
    demo_busy = 0;
    u32 result = cpu->r[0];
    *cpu = saved;
    return result;
}

static int demo_first_action(u32 dp, const char* name) {
    u32 list = rd32(dp + 4);
    if (!in_heap(list) || (int)rd32(dp + 8) < 1) return 0;
    u32 text = rd32(list);
    if (text < 0x100000u || text > 0x17fffe00u) return 0;
    return !strncmp((const char*)(g_mem + text), name, strlen(name));
}

int msr_coop_demo_init(Cpu* cpu, u32 dp) {   // 1: done here
    if (!test_enabled() || demo_busy || rd32(dp) != DEMO_PLAYER_VT) return 0;
    u8 fresh[DEMO_PLAYER_SIZE];
    memcpy(fresh, g_mem + dp, DEMO_PLAYER_SIZE);
    demo_guest_call(cpu, DEMO_INIT, dp, 0, 0);
    if (demo_first_action(dp, "DemoCourseStart")) {
        demo_active = dp;
        demo_active_scene = msr_scene_changes;
        demo_active_since = sched_now_ns();
    }
    if (trace_positions) {
        u32 list = rd32(dp + 4), text = in_heap(list) ? rd32(list) : 0;
        msr_receipt("2P test: demo player %08X (%.40s) at %.2fs", dp, text >= 0x100000u && text < 0x17fffe00u ? (const char*)(g_mem + text) : "-", sched_now_ns() / 1e9);
    }
    int kind = demo_first_action(dp, "DemoCourseStartShip") ? 2 :
               demo_first_action(dp, "DemoCourseStartFortress") || demo_first_action(dp, "DemoCourseStartCastleBig") ? 1 : 0;
    if (!kind) return 1;
    u32 two = demo_guest_call(cpu, GAME_NEW, DEMO_PLAYER_SIZE, 0, 0);
    if (!in_heap(two)) return 1;
    memcpy(g_mem + two, fresh, DEMO_PLAYER_SIZE);
    int form = p2_start_form(cpu);
    if (form >= 0) wr32(two + 0x80, (u32)form);   // the constructor's r1 (0x15ADEC), from 0x25B784
    msr_coop_brother_override = !p1_is_luigi;
    demo_guest_call(cpu, DEMO_INIT, two, 0, 0);
    msr_coop_brother_override = -1;
    demo_one = dp;
    demo_two = two;
    demo_kind = kind;
    demo_scene = msr_scene_changes;
    msr_receipt("2P: %s intro with both brothers (demo players %08X %08X, models %08X %08X)",
                kind == 2 ? "airship" : "castle", dp, two, rd32(dp + 0x3C), rd32(two + 0x3C));
    return 1;
}

void msr_coop_demo_call(Cpu* cpu, u32 dp, u32 fn) {
    if (demo_busy) return;
    if (dp == demo_active && fn == 0x15AD00u) {
        demo_active = 0;
        if (trace_positions) msr_receipt("2P test: demo player %08X appears at %.2fs", dp, sched_now_ns() / 1e9);
    }
    if (!demo_two || dp != demo_one) return;
    if (demo_scene != msr_scene_changes || rd32(demo_two) != DEMO_PLAYER_VT) { demo_two = 0; return; }
    if (fn == 0x15AD34u) {
        float m[12];
        memcpy(m, g_mem + dp + 0xC, sizeof m);
        if (demo_kind == 1) {          // beside: along the first player's own x axis
            m[3] += m[0] * DEMO_BESIDE; m[7] += m[4] * DEMO_BESIDE; m[11] += m[8] * DEMO_BESIDE;
        } else {                       // behind: back along his z axis (the way he faces)
            m[3] -= m[2] * DEMO_BEHIND; m[7] -= m[6] * DEMO_BEHIND; m[11] -= m[10] * DEMO_BEHIND;
        }
        memcpy(g_mem + demo_two + 0xC, m, sizeof m);
    }
    demo_guest_call(cpu, fn, demo_two, 0, 0);
}

void msr_coop_item_collector(u32 sender) {   // 0: the question answered
    u32 actor = sender && test_enabled() ? tree_contact_player(sender) : 0;
    if (actor && actor != mario && trace_positions) msr_receipt("2P test: %s picks up a power-up", player_name(actor));
    item_collector = actor;
}

// Checkpoint flags (RestartObj): the flag turns when a player comes near (its waiting state's
// check, 0x3531B4), and its passed state 0x35308C sets the emblem (the FlagPattern frame) by the
// game's brother (0x277CE4, pre-patch at 0x3530B4: r4 the flag). In co-op the emblem is the
// brother of the player nearer the flag then. A flag already passed when the course restarts there
// is made again (0x121DA4 sets its emblem the same way, pre-patch at 0x121DE8): its emblem is kept
// by position for the scene.
enum { FLAGS = 24 };
static float flag_pos[FLAGS][3];
static int flag_two[FLAGS], flag_known;
static unsigned flag_known_scene = ~0u;

static float distance_sq(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

u32 msr_coop_checkpoint_luigi(u32 flag, u32 game_luigi, int passing) {
    if (!test_enabled() || !msr_coop_has_players()) return game_luigi;
    if (flag_known_scene != msr_scene_changes) { flag_known = 0; flag_known_scene = msr_scene_changes; }
    float pos[3], one[3], two_pos[3];
    if (!player_position(flag, pos)) return game_luigi;
    int k;
    for (k = 0; k < flag_known; k++)
        if (distance_sq(flag_pos[k], pos) < 50.0f * 50.0f) break;
    int two = -1;
    if (passing && player_position(mario, one) && player_position(luigi, two_pos)) {
        two = distance_sq(two_pos, pos) < distance_sq(one, pos);
        if (k == flag_known && flag_known < FLAGS) flag_known++;
        if (k < FLAGS) { memcpy(flag_pos[k], pos, 12); flag_two[k] = two; }
    } else if (k < flag_known) {
        two = flag_two[k];
    }
    if (two < 0) return game_luigi;
    u32 luigi_flag = two ? !game_luigi : (game_luigi != 0);
    msr_receipt("2P: checkpoint passed by player %d: %s's emblem", two ? 2 : 1, luigi_flag ? "Luigi" : "Mario");
    return luigi_flag;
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
        msr_receipt("2P test: %s bound by the object at return address %08X", player_name(actor), caller);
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
    if (note_scene != COURSE_ID) { memset(note_slots, 0, sizeof note_slots); note_scene = COURSE_ID; }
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
    if (actor) msr_receipt("2P test: object %08X message %X from %s", object, message, player_name(actor));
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
        msr_receipt("2P test: tree grab from %s", player_name(actor));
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

void msr_coop_note_place(u32 controller, u32 lr, u32 sp) {
    if (!trace_positions || !mario) return;
    const char* who = controller == rd32(mario + 0x94) ? "player 1" : luigi && controller == rd32(luigi + 0x94) ? "player 2" : NULL;
    if (!who) return;
    static u64 last; u64 now = sched_now_ns();
    if (now - last < 200000000ull) return;
    last = now;
    char text[400];
    int n = snprintf(text, sizeof text, "2P test: %s placed at %.2fs, lr %08X, stack", who, now / 1e9, lr);
    for (u32 a = sp, k = 0; a < sp + 0x300 && k < 12; a += 4) {
        u32 w = rd32(a);
        if (w >= 0x100000u && w < 0x3A0000u && !(w & 3)) { n += snprintf(text + n, sizeof text - n, " %08X", w); k++; }
    }
    msr_receipt("%s", text);
}

void msr_coop_death_area(u32 inside, u32 pos, u32 caller) {
    if (!inside || !msr_coop_has_players()) return;
    for (int i = 0; i < 2; i++) {
        u32 pose = rd32((i ? luigi : mario) + 0x14);
        if (in_heap(pose) && !memcmp(g_mem + pose + 4, g_mem + pos, 12)) area_death[i] = 1;
    }
    if (!trace_positions) return;
    static u32 last_caller; static u64 last_at;
    u64 now = sched_now_ns();
    if (caller == last_caller && now - last_at < 500000000ull) return;
    last_caller = caller; last_at = now;
    float p[3]; memcpy(p, g_mem + pos, 12);
    msr_receipt("2P test: in a DeathArea at %.0f %.0f %.0f (position %08X), checked from %08X at %.2fs", p[0], p[1], p[2], pos, caller, now / 1e9);
}

void msr_coop_create(Cpu* cpu, u32 primary, u32 scene, u32 heap, u32 spawn, u32 config) {
    if (!test_enabled() || spawning || !in_heap(primary) || rd32(primary) != PLAYER_VTABLE) return;
    if (primary == mario && player_scene == COURSE_ID) {
        // The course made again (a restart after a miss): Luigi's old actor is gone with it.
        course_runs = (course_runs + 1) & 63u;
        pipe_rider = 0;
        memset(pending_moves, 0, sizeof pending_moves);
        msr_receipt("2P: the course starts again at %.2fs", sched_now_ns() / 1e9);
    }
    mario = primary;
    entered_course = 1;
    msr_draw_this_frame = 1;
    luigi = 0;
    player_scene = COURSE_ID;
    Cpu initial = *cpu;
    p1_is_luigi = rd32(config) == LUIGI_MODELS;
    u32 regs[3] = {p1_is_luigi ? MARIO_MODELS : LUIGI_MODELS, rd32(config + 4), p1_is_luigi ? MARIO_VOICE : LUIGI_VOICE};
    u32 cfg = (initial.r[13] - 0x30u) & ~7u;
    for (unsigned i = 0; i < 3; i++) wr32(cfg + 4 * i, regs[i]);

    msr_receipt("2P test: course player %08X (%s), creating %s with the course player constructor", primary,
                p1_is_luigi ? "Luigi" : "Mario", p1_is_luigi ? "Mario" : "Luigi");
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
            msr_receipt("2P test: player 2 (%s) actor %08X initialized (player 1 %08X)", player_name(luigi), luigi, mario);
            if (trace_positions) {
                u32 st = rd32(primary + 0x98), vt = in_heap(st) ? rd32(st) : 0;
                char text[400]; int n = snprintf(text, sizeof text, "2P test: player +0x98 %08X (Luigi's %08X) vtable %08X:", st, rd32(secondary + 0x98), vt);
                for (unsigned i = 0; vt && i < 20; i++) n += snprintf(text + n, sizeof text - n, " %X", rd32(vt + 4 * i));
                msr_receipt("%s", text);
            }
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
    // MSR_COOP_STICK=from,to,x,y,who[;...] (with MSR_COOP_TRACE): a test that holds a player's
    // circle pad (-156..156; who: 1 Mario, 2 Luigi, 3 both) from one second to another.
    const char* stick = trace_positions ? getenv("MSR_COOP_STICK") : NULL;
    for (unsigned item = 0; stick && *stick && item < 16; item++) {
        extern s16 msr_circle_x, msr_circle_y;
        unsigned from, to, who;
        int sx, sy;
        if (sscanf(stick, "%u,%u,%d,%d,%u", &from, &to, &sx, &sy, &who) == 5 && second >= from && second < to) {
            if (who & 1) { msr_circle_x = (s16)sx; msr_circle_y = (s16)sy; }
            if (who & 2) { msr_luigi_circle_x = (s16)sx; msr_luigi_circle_y = (s16)sy; }
        }
        stick = strchr(stick, ';');
        if (stick) stick++;
    }
    static unsigned scene_seen;
    if (trace_positions && scene_seen != msr_scene_changes) {
        scene_seen = msr_scene_changes;
        msr_receipt("2P test: scene change %u at %.2fs (Mario %08X, Luigi %08X)", scene_seen, ns / 1e9, mario, luigi);
    }
    if (!entered_course) {
        if (!auto_enter) return;
        extern s16 msr_circle_x;
        static unsigned pressed_second;
        if (ns < boot_right_until) msr_circle_x = 156;
        else if (ns >= 2200000000ull && ns < boot_timeout && ns % 1800000000ull < 400000000ull) {   // wider than a fast-boot frame (12 VBlanks)
            msr_buttons |= 1;
            if (pressed_second != second + 1) { pressed_second = second + 1; msr_receipt("2P test: boot presses A at %.2fs", ns / 1e9); }
        }
        return;
    }
    if (!trace_positions || !luigi || second == last_second || player_scene != COURSE_ID) return;
    last_second = second;
    log_player_one_callers(second);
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

