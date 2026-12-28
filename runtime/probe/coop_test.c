// Experimental second player using the USA Rev 1 course's own player constructor.
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bottom_screen.h"
#include "coop_hud.h"
#include "msr_cpu.h"
#include "msr_log.h"
#include "revive_prompt_art.h"
#include "sched.h"

void F_002932A8(Cpu* c);
void F_002768A4(Cpu* c);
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
    PLAYER_BOUND_SENSOR = 0x8c,
    PLAYER_CLIMB_CONTROLLER = 0x94,
    TREE_CLIMB_STATE = 0x60,
    TREE_CLIMB_STATE_SIZE = 0x24,
    TREE_CLIMBER = 0x10,
};

s16 msr_luigi_circle_x, msr_luigi_circle_y;
static Cpu* luigi_tree_input;
static Cpu* telescope_input_cpu;
static atomic_int telescope_second_controller;
static int player_parked(u32 actor);
static int enabled = -1;
static int spawning, entered_course, course_entrance, trace_positions;
static int hint_spawn;
static u32 mario, luigi;
static Cpu* player_two_cpu;
static unsigned last_second;
static u64 boot_right_until;
extern volatile unsigned msr_scene_changes;
// One course run: a scene, or the same scene again after a miss (the restart makes the course's
// actors again, the player at the same address).
static unsigned course_runs;
#define COURSE_ID (msr_scene_changes * 64u + course_runs)
static unsigned player_scene;
static unsigned house_course;
extern int msr_draw_this_frame;
static u32 demo_one, demo_two;
static int demo_loading, demo_story_cast;
static u32 game_over_one, game_over_two;
static unsigned game_over_scene;
static unsigned demo_scene;

// MSR_COOP_ENTER_W1_1 (with MSR_COOP_TRACE): scripted tests press through the menus into
// World 1-1 as the launcher once did (A presses, the map's first node), fast-forwarding the boot.
enum { WORLD_8_FINAL_COURSE_LIST = 9, SPECIAL_8_COURSE_LIST = 17 };
static int auto_enter, final_world, final_castle_loading;
static u64 final_map_ready;
static const u64 boot_timeout = 180000000000ull;

static int test_enabled(void) {
    if (enabled < 0) {
        const char* mode = getenv("MSR_COOP_W1_1");
        enabled = mode && !strcmp(mode, "1");
        trace_positions = enabled && getenv("MSR_COOP_TRACE") != NULL;
        const char* finale = enabled ? getenv("MSR_COOP_FINAL_TEST") : NULL;
        if (finale && !strcmp(finale, "world8")) final_world = WORLD_8_FINAL_COURSE_LIST;
        if (finale && !strcmp(finale, "crown")) final_world = SPECIAL_8_COURSE_LIST;
        auto_enter = final_world || (trace_positions && getenv("MSR_COOP_ENTER_W1_1") != NULL);
    }
    return enabled;
}

int msr_coop_default_player_count(void) {
    int coop = test_enabled();
    return auto_enter ? 0 : 1 + coop;
}

int msr_coop_map_can_swap(int unlocked) {
    return unlocked || test_enabled();
}

void msr_coop_choose_player_count(int count) {
    enabled = count == 2;
    trace_positions = enabled && getenv("MSR_COOP_TRACE") != NULL;
}

int msr_coop_final_test_world(void) {
    test_enabled();
    return final_world;
}

int msr_coop_skip_map_preload(void) {
    if (final_world != WORLD_8_FINAL_COURSE_LIST || entered_course) return 0;
    final_castle_loading = 1;
    return 1;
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
    if (final_world) return;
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

static u32 player_form_holder(u32 actor) {
    u32 data = rd32(actor + 0x74);
    return in_heap(data) ? rd32(data + 0x40) : 0;
}

// Player one is whoever the save has selected (Luigi once he is unlocked and picked on the world
// map); player two is the other brother. "mario" and "luigi" below are player one and player two.
static int p1_is_luigi;
static const char* player_name(u32 actor) { return (actor == luigi) != p1_is_luigi ? "Luigi" : "Mario"; }

int msr_coop_has_players(void) {
    return luigi && player_scene == COURSE_ID;
}

// The pause layouts keep the scheduler running for input and menu animations.
// Subtract the time they are open from the co-op grace periods.
static struct {
    unsigned course;
    u64 started, total;
} catch_up_pause;

static u64 catch_up_time(u64 now) {
    if (catch_up_pause.course != COURSE_ID) return now;
    return (catch_up_pause.started ? catch_up_pause.started : now) - catch_up_pause.total;
}

void msr_coop_catch_up_pause(int paused) {
    if (!msr_coop_has_players()) return;
    if (catch_up_pause.course != COURSE_ID) {
        memset(&catch_up_pause, 0, sizeof catch_up_pause);
        catch_up_pause.course = COURSE_ID;
    }
    if (paused == (catch_up_pause.started != 0)) return;
    u64 now = sched_now_ns();
    if (paused) {
        catch_up_pause.started = now;
    } else {
        catch_up_pause.total += now - catch_up_pause.started;
        catch_up_pause.started = 0;
    }
    if (trace_positions) msr_receipt("2P test: catch-up clock %s at %.2fs", paused ? "paused" : "resumed", now / 1e9);
}

// The native resolver looks for a Luigi-specific action before using the shared action.
// The course's Player actor exposes the shared "Mario" name for its animation bank.
// Standalone map and demo models instead keep the character's actual model name.
u32 msr_coop_animation_character(Cpu* cpu, u32 model, u32 selected) {
    if (!test_enabled() || !in_heap(model)) return selected;
    if (rd32(model) == PLAYER_VTABLE && player_scene == COURSE_ID) {
        if (model == mario) return p1_is_luigi;
        if (model == luigi || (spawning && cpu == player_two_cpu)) return !p1_is_luigi;
    }
    if (rd32(model) != 0x3C6A14u) return selected;
    u32 wrapper = rd32(model + 0x28);
    u32 name = in_heap(wrapper) ? rd32(wrapper + 4) : 0;
    if (!in_heap(name) && (name < 0x100000u || name > 0x3DFFF8u)) return selected;
    const char* character = (const char*)(g_mem + name);
    if (!strncmp(character, "Luigi", 5)) return 1;
    if (!strncmp(character, "Mario", 5)) return 0;
    return selected;
}

void msr_coop_animation_playback(u32 player, u32 action) {
    if (!trace_positions || !msr_coop_has_players() || (player != mario && player != luigi) ||
        action < 0x100000u || action >= 0x17fffe00u) return;
    const char* name = (const char*)(g_mem + action);
    unsigned action_bit = !strcmp(name, "Wait") ? 1u : !strcmp(name, "Move") ? 2u :
                          !strcmp(name, "LuigiWait") ? 4u : !strcmp(name, "LuigiMove") ? 8u : 0;
    static unsigned scene;
    static unsigned logged[2];
    if (scene != COURSE_ID) { scene = COURSE_ID; logged[0] = logged[1] = 0; }
    unsigned* seen = &logged[player == luigi];
    if (!action_bit || (*seen & action_bit)) return;
    *seen |= action_bit;
    msr_receipt("2P test: player %d (%s) resolved animation %s", 1 + (player == luigi), player_name(player), name);
}

static u32 revive_arrival_hold(Cpu* cpu, u32 actor, u32 held);

// Both actors are initialized from the same course spawn. The intro only holds the
// registered player, so give player two the same suspended update until the release.
u32 msr_coop_entrance_hold(Cpu* cpu, u32 actor, u32 held) {
    if (!msr_coop_has_players()) return held;
    if (!course_entrance) return revive_arrival_hold(cpu, actor, held);
    if (actor == mario && !held) {
        course_entrance = 0;
        if (trace_positions) msr_receipt("2P test: both players released from the course entrance at %.2fs", sched_now_ns() / 1e9);
    }
    return held || (actor == luigi && rd8(mario + 0x138));
}

// The native movement check (0x32CB3C -> 0x32C3B8) reads the form transition's
// countdown at +0x14. Let the affected player finish that animation as usual while
// holding the other player's movement. The course also has its own hit-stop countdown.
int msr_coop_freeze_movement(u32 actor) {
    if (!msr_coop_has_players() || (actor != mario && actor != luigi)) return 0;
    if (player_parked(actor)) return 1;
    u32 peer = actor == mario ? luigi : mario;
    u32 transition = rd32(peer + 0xac);
    u32 manager = rd32(SCENE_MANAGER);
    u32 course = in_heap(manager) ? rd32(manager + 0x4c) : 0;
    return (in_heap(transition) && rd32(transition + 0x14) != 0) ||
           (in_heap(course) && rd32(course) == 0x3c52c8 && (s32)rd32(course + 0x2c) > 0);
}

// Players are moved with their action controller's own placement call (vtable slot 2, the
// call note blocks use to carry a bound player). Moves wait for a game thread to run them.
void F_002698A4(Cpu* c);
static void place_bound_player(Cpu* cpu, u32 controller, const float pos[3]);
static int rainbow_active(void);
static void remove_propeller_box(Cpu* cpu, u32 actor, int at_goal);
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

// A pipe or warp box holds the camera leader until its co-op ride finishes.
static u32 pipe_rider;
static void portal_frame(Cpu* cpu);

static int player_position(u32 actor, float pos[3]) {
    u32 pose = rd32(actor + 0x14);
    if (!in_heap(pose)) return 0;
    memcpy(pos, g_mem + pose + 4, 12);
    return 1;
}

static float distance_sq(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

// The camera follows the player in the lead, as in Super Mario 3D World. The game's camera asks
// the scene for player one (0x189158) in three places: its target update (0x2CFBB4: the position
// it follows and the player's state), the CameraArea lookup (0x180A08) and the CameraWaveArea
// lookup (0x159CB4). Those reads get the leader; everything else still gets Mario.
// The lead is measured along the camera's own horizontal view direction (into the screen), from
// its position and look-at point each course frame (0x140408), and changes hands only past a
// margin. A player who falls far behind or below the leader leaves play until they rejoin.
enum { LEAD_MARGIN = 400, LOST_DISTANCE = 1800, LOST_DROP = 2200 };
static u32 camera_leader;               // the actor the camera follows (0: player one)
static unsigned leader_scene;
static float view_x, view_z = -1.0f;    // the camera's horizontal view direction
static u64 lost_since;
static u32 pending_lost_player;

enum { TELESCOPE_BIND = 0x38, TELESCOPE_RELEASE = 0x3A };
#define TELESCOPE_CAMERA_RETURN_NS 333333334ull  // native 20 VBlank return transition
static struct {
    unsigned course;
    u32 scope, viewer, parked;
    u64 camera_return_until;
    unsigned revive_pressed;
} telescope;

static int telescope_parked(u32 actor) {
    return actor && telescope.course == COURSE_ID && actor == telescope.parked;
}

int msr_coop_telescope_player_two(void) {
    return msr_coop_has_players() && atomic_load_explicit(&telescope_second_controller, memory_order_relaxed);
}

static int telescope_has_camera(u64 now) {
    return telescope.course == COURSE_ID && (telescope.scope || now < telescope.camera_return_until);
}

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
// for both to fit. Past FRAME_FULL apart it gives way, by FRAME_MAX, to the leader alone.
// Both eased, so changes never jump.
enum { FRAME_FULL = 1100, FRAME_MAX = 1550, FRAME_EDGE = 220, FRAME_BACK_MAX = 1800 };
static float frame_shift[3], frame_back;
static unsigned frame_scene = ~0u;

static float frame_weight(const float a[3], const float b[3]) {
    // Leave more room above and below as players climb or use propeller boxes.
    float dx = a[0] - b[0], dy = 0.65f * (a[1] - b[1]), dz = a[2] - b[2];
    float d = sqrtf(dx * dx + dy * dy + dz * dz);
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
static u32 last_death_player;

static int leader_frame(u32 cam);

static int demo_playing(void);
static int airship_course(void);
static int goal_in_progress(void);
static u32 goal_rider(void);
static void goal_camera_frame(u32 cam);

void msr_coop_camera_frame(u32 cam) {
    if (!test_enabled() || demo_playing()) return;
    if (telescope_has_camera(sched_now_ns())) {
        memset(frame_shift, 0, sizeof frame_shift);
        frame_back = 0;
        lost_since = 0;
        pending_lost_player = 0;
        return;
    }
    if (goal_rider()) { goal_camera_frame(cam); return; }
    if (!camera_follows_leader()) return;
    int both = leader_frame(cam);
    if (camera_mode() == 2) frame_both(cam, both);
}

// Returns whether both players are up and may be framed together.
static int leader_frame(u32 cam) {
    if (!msr_coop_has_players() || leader_scene != COURSE_ID) {
        camera_leader = 0;
        leader_scene = COURSE_ID;
        lost_since = 0;
        pending_lost_player = 0;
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
    if (all_down()) {   // the miss sequence follows the last player who went down
        camera_leader = last_death_player ? last_death_player : mario;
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
    if (!pipe_rider && !framed) {   // a pipe or warp box settles both players first
        u32 next = camera_leader;
        if (camera_leader == mario && luigi_ahead > mario_ahead + LEAD_MARGIN) next = luigi;
        if (camera_leader == luigi && mario_ahead > luigi_ahead + LEAD_MARGIN) next = mario;
        if (next != camera_leader) {
            camera_leader = next;
            lost_since = 0;
            if (trace_positions) msr_receipt("2P test: the camera follows %s at %.2fs", player_name(next), sched_now_ns() / 1e9);
        }
    }

    return !pipe_rider;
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
// no "Too Bad" plays. After REVIVE_NS the downed player can press A to come back. Both down:
// the game's own miss sequence. A player is dead as the scene itself judges player one: through
// the player's +0x98 interface, slot 0x04 (0x32B6AC, a count past 90) or slot 0x10 (0x26EAD0, the
// current state a kind of the death states, pits and the rest). A DeathArea entered by player two
// is caught at the area check too (msr_coop_death_area).
enum { WAIT_STATE_VT = 0x3CC450, DEATH_QUERY = 0x26EAD0, PWING_LAND_ACTION = 0x3AE0C0,
       GUEST_ZERO_VECTOR = 0x4305F8 };
#define REVIVE_NS 10000000000ull
#define REJOIN_NS 3000000000ull
#define REVIVE_ARRIVAL_LIMIT_NS 4000000000ull
static u32 wait_state[2];        // each player's standing state object, to come back in
static int down[2];
static int left_behind[2];
static u64 down_at[2];
static int both_down;
static unsigned deaths_scene;
static int area_death[2];        // set by the DeathArea check
static int deaths_armed;         // both players initialized and released into the course
static u32 judged_state[2];      // the state last judged, and the verdict
static int judged_dead[2];
static unsigned revive_a_held, revive_a_previous;
static int map_recovery_player = -1;
static int map_recovery_slot = -1;
static struct {
    unsigned course;
    u64 requested, started;
    float landing[3];
} revive_arrival[2];

// Logical A, bit 0 for player 1 and bit 1 for player 2. The platform supplies the held inputs.
void msr_coop_set_revive_a(unsigned held) {
    revive_a_held = held;
}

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

static u32 other_player(u32 actor) {
    return actor == mario ? luigi : mario;
}

static int player_alive(Cpu* cpu, u32 actor) {
    int i = actor == luigi;
    return actor && !telescope_parked(actor) &&
           (deaths_scene != COURSE_ID || (!down[i] && !area_death[i])) && !player_dead(cpu, actor);
}

void F_0032CB04(Cpu* c);

u32 msr_coop_flip_jump(Cpu* cpu, u32 primary_jump) {
    if (!msr_coop_has_players()) return primary_jump;
    u32 jumper = primary_jump && player_alive(NULL, mario) ? mario : 0;
    if (!jumper && player_alive(NULL, luigi)) {
        u32 action = rd32(luigi + 0x98);
        if (in_heap(action)) {
            Cpu guest = *cpu;
            guest.r[0] = action;
            guest.r[14] = 0;
            F_0032CB04(&guest);
            if (guest.r[0]) jumper = luigi;
        }
    }
    if (!jumper) return 0;

    // Share the accepted jump across the group, then gate the next one for 500 ms.
    static unsigned flip_course;
    static u64 last_flip;
    u64 now = sched_now_ns();
    if (flip_course == COURSE_ID && now - last_flip < 500000000ull)
        return now - last_flip < 16666667ull;
    flip_course = COURSE_ID;
    last_flip = now;
    if (trace_positions) msr_receipt("2P test: %s triggered a flip panel at %.2fs", player_name(jumper), now / 1e9);
    return 1;
}

int msr_coop_ignore_dead_contact(Cpu* cpu, u32 actor) {
    if (!msr_coop_has_players() || (actor != mario && actor != luigi)) return 0;
    int i = actor == luigi;
    return player_parked(actor) || !player_alive(cpu, actor) ||
           (revive_arrival[i].course == COURSE_ID && revive_arrival[i].requested);
}

// The sensor keeper removes the player's hit sensors from the native contact lists.
static void player_contact_enabled(Cpu* cpu, u32 actor, int enabled) {
    u32 keeper = rd32(actor + 0x30);
    if (!in_heap(keeper)) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = keeper;
    msr_call_indirect(&guest, enabled ? 0x24B8F8u : 0x24AE00u);
    if (trace_positions)
        msr_receipt("2P test: %s's hit sensors %s at %.2fs",
                    player_name(actor), enabled ? "restored" : "disabled", sched_now_ns() / 1e9);
}

enum { SAVE_LIVES = 0x3E, RECORD_SIZE = 0x60, RECOVERY_LIVES = 5 };
#define P2_SLOTS 8

static u32 active_save_data(void) {
    // GameData::instance and its active SaveData, as used by the native lives counter.
    static const u16 links[] = {0x14, 0x1C, 0x90, 0x1B0, 0x20};
    u32 p = rd32(0x3E23C4u);
    for (unsigned i = 0; i < sizeof links / sizeof links[0]; i++) {
        if (!in_heap(p)) return 0;
        p = rd32(p + links[i]);
    }
    return in_heap(p) ? p : 0;
}

static u32 active_save_record(void) {
    u32 data = active_save_data();
    if (!data) return 0;
    u32 base = rd32(data + 4), slot = rd32(data + 8);
    if (!in_heap(base) || slot >= P2_SLOTS) return 0;
    u32 record = base + slot * RECORD_SIZE;
    return in_heap(record) ? record : 0;
}

static int revive_ready(u64 now) {
    if (!msr_coop_has_players() || goal_rider() || deaths_scene != COURSE_ID || down[0] == down[1]) return -1;
    int i = down[1];
    u64 delay = left_behind[i] ? REJOIN_NS : REVIVE_NS;
    if (now - down_at[i] < delay || !player_alive(NULL, i ? mario : luigi)) return -1;
    if (left_behind[i]) return i;
    u32 record = active_save_record();
    return wait_state[i] && record && (s16)rd16(record + SAVE_LIVES) >= 1 ? i : -1;
}

static struct {
    unsigned course;
    u64 time;
    float dx, dy;
} spotlight;

u32 msr_coop_spotlight_subject(u32 primary) {
    return msr_coop_has_players() && !player_alive(NULL, mario) && player_alive(NULL, luigi) ? luigi : primary;
}

// GameSpotlight projects the lead at chest height, then passes the layout position to 0x25F7BC.
// Use the same native world-to-layout projection for the partner.
void msr_coop_spotlight(Cpu* cpu, u32 lead_xy) {
    spotlight.time = 0;
    if (!msr_coop_has_players() || !player_alive(NULL, mario) || !player_alive(NULL, luigi)) return;
    float partner[3], projected[2], lead[2];
    if (!player_position(luigi, partner)) return;
    partner[1] += 100.0f;
    Cpu guest = *cpu;
    u32 scratch = (guest.r[13] - 0x30u) & ~7u;
    guest.r[13] = scratch - 0x200u;
    guest.r[14] = 0;
    guest.r[0] = scratch;
    guest.r[1] = scratch + 0x10;
    memcpy(g_mem + guest.r[1], partner, sizeof partner);
    msr_call_indirect(&guest, 0x2711A0u);
    memcpy(projected, g_mem + scratch, sizeof projected);
    memcpy(lead, g_mem + lead_xy, sizeof lead);
    spotlight.dx = projected[0] - lead[0];
    spotlight.dy = projected[1] - lead[1];
    if (!(fabsf(spotlight.dx) < 1000.0f && fabsf(spotlight.dy) < 1000.0f)) return;
    spotlight.course = COURSE_ID;
    spotlight.time = sched_now_ns();
}

int msr_coop_spotlight_offset(float* dx, float* dy) {
    if (!spotlight.time || spotlight.course != COURSE_ID ||
        sched_now_ns() - spotlight.time > 200000000ull) return 0;
    *dx = spotlight.dx;
    *dy = spotlight.dy;
    return *dx * *dx + *dy * *dy >= 1.0f;
}

void F_00132B94(Cpu* cpu);
void F_00132A28(Cpu* cpu);
void F_00118C80(Cpu* cpu);
void F_00225C44(Cpu* cpu);
void F_00326184(Cpu* cpu);
static u32 player_model_holder(u32 actor);

static void revive_visibility(Cpu* cpu, u32 actor, int visible) {
    u32 holder = player_model_holder(actor);
    if (!holder) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = holder;
    guest.r[14] = 0;
    msr_call_indirect(&guest, visible ? 0x1825C8u : 0x182504u);
}

static void place_reviving_player(Cpu* cpu, u32 actor, int i) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    place_bound_player(&guest, rd32(actor + PLAYER_CLIMB_CONTROLLER), revive_arrival[i].landing);
}

// The P-Wing demo plays PatapataWingEnd on the live player's active model.
// The clip animates the descent from above the placement point. Use the native
// per-player demo hold so the player's movement doesn't replace that animation.
static u32 revive_arrival_hold(Cpu* cpu, u32 actor, u32 held) {
    if (actor != mario && actor != luigi) return held;
    int i = actor == luigi;
    if (revive_arrival[i].course != COURSE_ID || !revive_arrival[i].requested) return held;
    u64 now = sched_now_ns();
    u64 started = revive_arrival[i].started;
    if (!started) {
        if (down[i]) {
            revive_arrival[i].requested = 0;
            return held;
        }
        if (now - revive_arrival[i].requested < REVIVE_ARRIVAL_LIMIT_NS &&
            (held || !in_heap(player_state(actor)) || player_dead(cpu, actor))) return held;
    } else if (!held) {
        revive_arrival[i].requested = 0;
        player_contact_enabled(cpu, actor, 1);
        return held;
    }

    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    u32 demo_player = guest.r[13];
    wr32(demo_player, actor);   // native demo accessor: the course player is its first word
    guest.r[13] -= 8;
    if (!started) {
        if (now - revive_arrival[i].requested >= REVIVE_ARRIVAL_LIMIT_NS) {
            place_reviving_player(&guest, actor, i);
            revive_visibility(cpu, actor, 1);
            revive_arrival[i].requested = 0;
            player_contact_enabled(cpu, actor, 1);
            return held;
        }
        guest.r[0] = actor;
        F_00132B94(&guest);
        if (!guest.r[0]) {
            place_reviving_player(&guest, actor, i);
            revive_visibility(cpu, actor, 1);
            revive_arrival[i].requested = 0;
            player_contact_enabled(cpu, actor, 1);
            return held;
        }
        place_reviving_player(&guest, actor, i);
        guest.r[0] = demo_player;
        guest.r[1] = PWING_LAND_ACTION;
        guest.r[14] = 0;
        F_00225C44(&guest);
        revive_visibility(cpu, actor, 1);
        revive_arrival[i].started = now;
        if (trace_positions) msr_receipt("2P test: %s starts the P-Wing revival landing at %.2fs",
                                        player_name(actor), now / 1e9);
        return 1;
    }

    guest.r[0] = demo_player;
    F_00326184(&guest);
    if (!guest.r[0] && !down[i] && now - started < REVIVE_ARRIVAL_LIMIT_NS) return 1;
    guest.r[0] = demo_player;
    guest.r[1] = GUEST_ZERO_VECTOR;
    guest.r[14] = 0;
    F_00118C80(&guest);
    guest.r[0] = actor;
    guest.r[14] = 0;
    F_00132A28(&guest);
    revive_arrival[i].requested = 0;
    if (!down[i]) player_contact_enabled(cpu, actor, 1);
    if (trace_positions) msr_receipt("2P test: %s finishes the P-Wing revival landing at %.2fs",
                                    player_name(actor), now / 1e9);
    return 0;
}

static struct {
    int x, y, player;
    unsigned course;
    u64 time;
} revive_prompt;

#define PORTAL_CUE_NS 250000000ull
static struct {
    float from[3], to[3], screen[2][2];
    unsigned course;
    u64 started, projected;
    int character, drawn;
} portal_cue;

static float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static int normalize3(float v[3]) {
    float length = sqrtf(dot3(v, v));
    if (!(length > 0.001f)) return 0;
    for (int i = 0; i < 3; i++) v[i] /= length;
    return 1;
}

typedef struct { float eye[3], forward[3], right[3], up[3]; } HudCamera;
static struct {
    HudCamera camera;
    unsigned course;
    float far_depth;
} enemy_view;

static int hud_camera(u32 cam, HudCamera* view) {
    if (cam < 0x08000000u || cam >= 0x18000000u - 0x60u || demo_playing()) return 0;
    memcpy(view->eye, g_mem + cam + 0x34, sizeof view->eye);
    memcpy(view->forward, g_mem + cam + 0x40, sizeof view->forward);
    memcpy(view->up, g_mem + cam + 0x4C, sizeof view->up);
    for (int i = 0; i < 3; i++) view->forward[i] -= view->eye[i];
    if (!normalize3(view->forward)) return 0;
    for (int i = 0; i < 3; i++)
        view->right[i] = view->forward[(i + 1) % 3] * view->up[(i + 2) % 3] -
                         view->forward[(i + 2) % 3] * view->up[(i + 1) % 3];
    if (!normalize3(view->right)) return 0;
    for (int i = 0; i < 3; i++)
        view->up[i] = view->right[(i + 1) % 3] * view->forward[(i + 2) % 3] -
                      view->right[(i + 2) % 3] * view->forward[(i + 1) % 3];
    return 1;
}

static int hud_project(const HudCamera* view, const float world[3], float screen[2], int allow_offscreen) {
    float pos[3];
    for (int i = 0; i < 3; i++) pos[i] = world[i] - view->eye[i];
    float depth = dot3(pos, view->forward);
    extern float msr_main_proj[2][16];
    const float* projection = msr_main_proj[0];
    if (!(projection[0] > 0.0f && projection[5] > 0.0f) || (!allow_offscreen && depth <= 1.0f)) return 0;
    depth = fmaxf(depth, 1.0f);
    screen[0] = 200.0f * (1.0f + projection[0] * dot3(pos, view->right) / depth - projection[2]);
    screen[1] = 120.0f * (1.0f - projection[5] * dot3(pos, view->up) / depth + projection[6]);
    return isfinite(screen[0]) && isfinite(screen[1]);
}

static int enemy_in_camera(u32 clipping) {
    if (enemy_view.course != COURSE_ID || enemy_view.far_depth <= 0.0f) return 0;
    u32 center = rd32(clipping + 4);
    if (!in_heap(center)) return 0;
    extern float msr_main_proj[2][16];
    const float* projection = msr_main_proj[0];
    if (!(projection[0] > 0.0f && projection[5] > 0.0f)) return 0;

    float pos[3], radius;
    memcpy(pos, g_mem + center, sizeof pos);
    memcpy(&radius, g_mem + clipping + 8, sizeof radius);
    radius = fmaxf(radius, 0.0f);
    const HudCamera* view = &enemy_view.camera;
    for (int i = 0; i < 3; i++) pos[i] -= view->eye[i];
    float depth = dot3(pos, view->forward);
    if (!(depth > 0.0f && depth <= enemy_view.far_depth + radius)) return 0;

    // Test the enemy's bounds against the main viewport's side planes.
    float x = projection[0] * dot3(pos, view->right) - projection[2] * depth;
    float y = projection[5] * dot3(pos, view->up) - projection[6] * depth;
    return fabsf(x) <= depth + radius * (projection[0] + 1.0f) &&
           fabsf(y) <= depth + radius * (projection[5] + 1.0f);
}

static float player_head_height(u32 actor) {
    u32 form = player_form_holder(actor);
    return in_heap(form) && rd32(form) == 1 ? 100.0f : 150.0f;
}

static int portal_cue_active(u64 now) {
    return portal_cue.started && portal_cue.course == COURSE_ID && catch_up_time(now) - portal_cue.started < PORTAL_CUE_NS;
}

// Check the completed camera pose, after the co-op framing and native camera
// adjustment, so a player who can still see their character keeps control.
static void check_offscreen_rejoin(u32 cam, u64 now) {
    u32 trailer = other_player(camera_leader);
    float lead[3], trail[3];
    if (leader_scene != COURSE_ID || !camera_leader || !camera_follows_leader() ||
        !msr_coop_has_players() || pipe_rider || goal_in_progress() || rainbow_active() ||
        airship_course() || telescope_has_camera(now) ||
        !player_alive(NULL, camera_leader) || !player_alive(NULL, trailer) ||
        !player_position(camera_leader, lead) || !player_position(trailer, trail)) {
        lost_since = 0;
        return;
    }
    float dx = trail[0] - lead[0], dz = trail[2] - lead[2];
    if (dx * dx + dz * dz <= (float)LOST_DISTANCE * LOST_DISTANCE && lead[1] - trail[1] <= LOST_DROP) {
        lost_since = 0;
        return;
    }

    HudCamera view;
    extern float msr_main_proj[2][16];
    if (!hud_camera(cam, &view) || !(msr_main_proj[0][0] > 0.0f && msr_main_proj[0][5] > 0.0f)) {
        lost_since = 0;
        return;
    }
    // Give the player's body a margin at the edges of the top screen.
    for (int i = 0; i < 3; i++) {
        float screen[2];
        if (hud_project(&view, trail, screen, 0) &&
            screen[0] >= -20.0f && screen[0] <= 420.0f &&
            screen[1] >= -20.0f && screen[1] <= 260.0f) {
            lost_since = 0;
            return;
        }
        trail[1] += 0.5f * player_head_height(trailer);
    }

    if (!lost_since) lost_since = now;
    if (now - lost_since >= 750000000ull) {
        pending_lost_player = trailer;
        lost_since = 0;
    }
}

void msr_coop_hud_camera(u32 cam) {
    u64 now = sched_now_ns();
    check_offscreen_rejoin(cam, now);
    int player = revive_ready(now), show_portal = portal_cue_active(now);
    revive_prompt.player = -1;
    enemy_view.far_depth = 0.0f;
    int shared_view = msr_coop_has_players() && camera_mode() == 2 && !course_entrance &&
                      !pipe_rider && !goal_rider() && !telescope_has_camera(now);
    HudCamera view;
    if ((player < 0 && !show_portal && !shared_view) || !hud_camera(cam, &view)) return;
    if (shared_view) {
        float farthest = 0.0f;
        const u32 players[] = {mario, luigi};
        for (int i = 0; i < 2; i++) {
            float pos[3];
            if (!player_alive(NULL, players[i]) || !player_position(players[i], pos)) continue;
            for (int j = 0; j < 3; j++) pos[j] -= view.eye[j];
            farthest = fmaxf(farthest, dot3(pos, view.forward));
        }
        if (farthest > 0.0f) {
            // The stock actor frustum stops 2,000 units from the camera. Give the
            // shared view that reach ahead of the players as the camera pulls back.
            enemy_view.far_depth = farthest + 2000.0f;
            enemy_view.camera = view;
            enemy_view.course = COURSE_ID;
        }
    }
    if (show_portal && !portal_cue.projected && hud_project(&view, portal_cue.from, portal_cue.screen[0], 1) &&
        hud_project(&view, portal_cue.to, portal_cue.screen[1], 1))
        portal_cue.projected = now;
    if (player < 0) return;
    u32 survivor = player ? mario : luigi;
    float pos[3], screen[2];
    if (!player_position(survivor, pos)) return;
    pos[1] += player_head_height(survivor);
    if (!hud_project(&view, pos, screen, 0)) return;
    float x = screen[0], y = screen[1];
    if (!(x >= -8.0f && x <= 408.0f && y >= -8.0f && y <= 248.0f)) return;
    x += x + REVIVE_ART_WIDTH + 12 < 400 ? 10 : -10 - REVIVE_ART_WIDTH;
    revive_prompt.x = (int)fmaxf(2, fminf(x, 398 - REVIVE_ART_WIDTH));
    revive_prompt.y = (int)fmaxf(2, fminf(y - REVIVE_ART_HEIGHT / 2, 238 - REVIVE_ART_HEIGHT));
    revive_prompt.player = player;
    revive_prompt.course = COURSE_ID;
    revive_prompt.time = now;
}

static void draw_hud_art(u8* pixels, int bytes_per_pixel, int left, int top,
                         const u8* art, int width, int height, unsigned opacity) {
    for (int y = 0; y < height; y++) {
        u8* dst = pixels + ((top + y) * 400 + left) * bytes_per_pixel;
        for (int x = 0; x < width; x++, dst += bytes_per_pixel) {
            const u8* src = art + (y * width + x) * 4;
            unsigned alpha = src[3] * opacity / 255;
            for (int c = 0; c < 3; c++) {
                int n = bytes_per_pixel == 4 ? 2 - c : c;  // GDI BGRX or PNG RGB
                dst[n] = (u8)((src[c] * alpha + dst[n] * (255 - alpha)) / 255);
            }
        }
    }
}

static void coop_hud_sprites(CoopHudSprite sprites[COOP_HUD_SLOTS]) {
    memset(sprites, 0, COOP_HUD_SLOTS * sizeof *sprites);
    u64 now = sched_now_ns();
    int player = revive_ready(now);
    if (player >= 0 && player == revive_prompt.player && revive_prompt.course == COURSE_ID &&
        now - revive_prompt.time <= 200000000ull)
        sprites[0] = (CoopHudSprite){revive_prompt.x, revive_prompt.y, player ^ p1_is_luigi, 255};

    if (!portal_cue_active(now) || !portal_cue.projected) return;
    const float edge = PORTAL_CUE_SIZE / 2.0f + 3.0f;
    float from[2], to[2];
    for (int i = 0; i < 2; i++) {
        float limit = (i ? 240.0f : 400.0f) - edge;
        from[i] = fminf(limit, fmaxf(edge, portal_cue.screen[0][i]));
        to[i] = fminf(limit, fmaxf(edge, portal_cue.screen[1][i]));
    }
    float t = (float)(catch_up_time(now) - portal_cue.started) / PORTAL_CUE_NS;
    float x = from[0] + (to[0] - from[0]) * t;
    float y = from[1] + (to[1] - from[1]) * t;
    unsigned opacity = (unsigned)(255.0f * fminf(1.0f, (1.0f - t) * 5.0f));
    int left = (int)(x - PORTAL_CUE_SIZE / 2.0f);
    int top = (int)fmaxf(0.0f, y - PORTAL_CUE_SIZE / 2.0f);
    sprites[1] = (CoopHudSprite){left, top, 2 + portal_cue.character, opacity};
    if (trace_positions && !portal_cue.drawn) {
        portal_cue.drawn = 1;
        msr_receipt("2P test: %s's portal icon drawn at %.3fs (%.0f, %.0f to %.0f, %.0f)",
                    portal_cue.character ? "Luigi" : "Mario", now / 1e9, from[0], from[1], to[0], to[1]);
    }
}

#ifdef __SWITCH__
const unsigned char* msr_coop_hud_art(int icon, int* width, int* height)
#else
static const unsigned char* msr_coop_hud_art(int icon, int* width, int* height)
#endif
{
    if (icon < 2) {
        *width = REVIVE_ART_WIDTH;
        *height = REVIVE_ART_HEIGHT;
        return &revive_art[icon][0][0][0];
    }
    *width = *height = PORTAL_CUE_SIZE;
    return &portal_circle_art[icon - 2][0][0][0];
}

void msr_coop_draw_hud(u8* pixels, int bytes_per_pixel) {
    CoopHudSprite sprites[COOP_HUD_SLOTS];
    coop_hud_sprites(sprites);
    for (int i = 0; i < COOP_HUD_SLOTS; i++) {
        const CoopHudSprite* sprite = &sprites[i];
        if (!sprite->opacity) continue;
        int width, height;
        const u8* art = msr_coop_hud_art(sprite->icon, &width, &height);
        draw_hud_art(pixels, bytes_per_pixel, sprite->x, sprite->y, art, width, height, sprite->opacity);
    }
}

#ifdef __SWITCH__
// The game thread owns the live HUD state. Pass one small snapshot to the
// display thread so it never needs to read guest memory or block the game.
static _Atomic u64 coop_hud_frame;

void msr_coop_hud_publish(void) {
    CoopHudSprite sprites[COOP_HUD_SLOTS];
    coop_hud_sprites(sprites);
    u64 frame = 0;
    for (unsigned i = 0; i < COOP_HUD_SLOTS; i++) {
        const CoopHudSprite* sprite = &sprites[i];
        u32 packed = (u32)sprite->x | ((u32)sprite->y << 9) |
                     ((u32)sprite->icon << 17) | (sprite->opacity << 19);
        frame |= (u64)packed << (32u * i);
    }
    atomic_store_explicit(&coop_hud_frame, frame, memory_order_release);
}

void msr_coop_hud_snapshot(CoopHudSprite sprites[COOP_HUD_SLOTS]) {
    u64 frame = atomic_load_explicit(&coop_hud_frame, memory_order_acquire);
    for (unsigned i = 0; i < COOP_HUD_SLOTS; i++) {
        u32 packed = (u32)(frame >> (32u * i));
        sprites[i] = (CoopHudSprite){packed & 511u, (packed >> 9) & 255u,
                                    (packed >> 17) & 3u, (packed >> 19) & 255u};
    }
}
#endif

static int all_down(void) {
    return msr_coop_has_players() && deaths_scene == COURSE_ID && deaths_armed &&
           (both_down || ((down[0] || player_dead(NULL, mario)) && (down[1] || player_dead(NULL, luigi))));
}

// The scrolling camera's 0x35EE6C builds its frustum and tests the player against the enabled
// left, right and bottom edges with a 100-unit margin. Keep the same 30-frame limit and native
// DeathCode transition for each player. The camera enters its death state only if both are down.
enum { SCROLL_DEATH_FRAMES = 30 };
void F_003302C0(Cpu* c);
void F_00330344(Cpu* c);
void F_003303C0(Cpu* c);

int msr_coop_scroll_deaths(Cpu* cpu, u32 boundary) {
    if (!test_enabled() || !msr_coop_has_players()) return 0;
    static unsigned frames[2], course;
    static u32 last_boundary;
    int active = deaths_scene == COURSE_ID && deaths_armed && !both_down && !demo_playing() && !pipe_rider;
    if (course != COURSE_ID || last_boundary != boundary || !active) {
        memset(frames, 0, sizeof frames);
        course = COURSE_ID;
        last_boundary = boundary;
    }
    if (!active) return 1;

    static void (*const inside_edge[])(Cpu*) = {F_003302C0, F_00330344, F_003303C0};
    u32 frustum = rd32(boundary + 0x60);
    Cpu check = *cpu;
    check.r[13] = (check.r[13] - 0x200u) & ~7u;
    int dead_count = 0, offscreen_death = 0;
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario;
        if (down[i] || player_dead(cpu, actor)) {
            frames[i] = 0;
            dead_count++;
            continue;
        }
        u32 pose = rd32(actor + 0x14);
        int outside = 0;
        if (in_heap(pose)) for (unsigned edge = 0; edge < 3; edge++) {
            if (!g_mem[boundary + 0x68 + edge]) continue;
            check.r[0] = frustum;
            check.r[1] = pose + 4;
            check.r[14] = 0;
            set_sf(&check, 0, 100.0f);
            inside_edge[edge](&check);
            if (!check.r[0]) { outside = 1; break; }
        }
        frames[i] = outside ? frames[i] + 1 : 0;
        if (frames[i] < SCROLL_DEATH_FRAMES) continue;

        // Same request as 0x2D1998 -> 0x18143C, addressed to the player who went offscreen.
        u32 data = rd32(actor + 0x74);
        u32 request = in_heap(data) ? rd32(data + 0x44) : 0;
        if (!in_heap(request) || !in_heap(rd32(request))) continue;
        wr32(rd32(request) + 4, rd32(request + 4));
        frames[i] = 0;
        dead_count++;
        offscreen_death = 1;
        if (trace_positions) msr_receipt("2P test: %s went offscreen at %.2fs", player_name(actor), sched_now_ns() / 1e9);
    }
    return offscreen_death && dead_count == 2 ? 2 : 1;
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

// The state machine ([+0x98]+8) uses the state interface whose +4 points back to the state object.
static void set_player_state(u32 actor, u32 state_interface) {
    u32 st = rd32(actor + 0x98);
    if (!in_heap(st) || !in_heap(rd32(st + 8)) || !in_heap(state_interface)) return;
    u32 machine = rd32(st + 8);
    wr32(machine + 4, state_interface);   // the machine changes over on its next step
}

// Back as Super Mario (or Super Luigi), as after a miss. The player's data block ([+0x74]) keeps
// the form at +0x194 (0 big, 1 small) and +0x198, inside the form object at +0x188 (vtable
// 0x3D0940); the object at +0x1B4 (vtable 0x3CD9A8) sets its byte +0x10 when a hit finds the
// player small, and the state machine moves to the death state for as long as it stays set
// (0x18144C, 0x2D2ACC, 0x32B6E8). The model holder (vtable 0x3CD9BC, in the actor) shows the form:
// its slot 0 (0x182704) changes over to the form pointed at by r1.
enum { FORM_VT = 0x3D0940, DEAD_FLAG_VT = 0x3CD9A8, MODEL_HOLDER_VT = 0x3CD9BC, MODEL_CHANGE = 0x182704 };
static u32 player_model_holder(u32 actor) {
    for (u32 offset = 0x400; offset < 0x700; offset += 4)
        if (rd32(actor + offset) == MODEL_HOLDER_VT) return actor + offset;
    return 0;
}

static void make_big(Cpu* cpu, u32 actor) {
    u32 data = rd32(actor + 0x74);
    if (!in_heap(data) || rd32(data + 0x188) != FORM_VT || rd32(data + 0x1B4) != DEAD_FLAG_VT) return;
    wr32(data + 0x194, 0);
    wr32(data + 0x198, 0);
    g_mem[data + 0x1B4 + 0x10] = 0;
    u32 holder = player_model_holder(actor);
    if (holder && rd32(holder + 0x2C) != 0) {
        Cpu saved = *cpu;
        cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
        cpu->r[14] = 0;
        cpu->r[0] = holder;
        cpu->r[1] = data + 0x194;
        msr_call_indirect(cpu, MODEL_CHANGE);
        *cpu = saved;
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

// Each star part has its own countdown, but 0x252F1C stops the shared music. Keep the music
// playing when the other star still has time. A downed player's power ends on the native timer.
enum { STAR_MUSIC_STOP_COUNT = 15 };

static u32 star_of(int i) {
    u32 actor = i ? luigi : mario;
    u32 data = in_heap(actor) ? rd32(actor + 0x74) : 0;
    // The native pickup (0x2CF81C) gets the star part from its player's data.
    u32 part = in_heap(data) ? rd32(data + 0x54) : 0;
    return in_heap(part) ? part : 0;
}

void msr_coop_star_started(u32 part) {
    if (!trace_positions || !msr_coop_has_players()) return;
    u32 actor = part == star_of(0) ? mario : part == star_of(1) ? luigi : 0;
    if (actor) msr_receipt("2P test: %s picked up a star at %.2fs", player_name(actor), sched_now_ns() / 1e9);
}

int msr_coop_star_keep_music(u32 ending_part) {
    if (!msr_coop_has_players()) return 0;
    int i = ending_part == star_of(1);
    if (!i && ending_part != star_of(0)) return 0;
    u32 other = i ? mario : luigi;
    u32 active = star_of(!i);
    int keep = active && g_mem[active + 0x19] && (s32)rd32(active + 0x1C) > STAR_MUSIC_STOP_COUNT &&
               player_alive(NULL, other);
    if (trace_positions) msr_receipt("2P test: %s's star ends at %.2fs (%s)", player_name(i ? luigi : mario),
                                     sched_now_ns() / 1e9, keep ? "keeping star music" : "stopping star music");
    return keep;
}

static void star_end(int i) {
    u32 c = star_of(i);
    if (!c || !g_mem[c + 0x19]) return;
    s32 count = (s32)rd32(c + 0x1C);
    if (count <= STAR_MUSIC_STOP_COUNT) return;
    wr32(c + 0x1C, STAR_MUSIC_STOP_COUNT);
    msr_receipt("2P: %s's star ends (down)", player_name(i ? luigi : mario));
}

static u32 player_wait_state(u32 actor) {
    // The player constructor stores the Wait state wrapper here before the entrance.
    u32 data = rd32(actor + 0x74);
    u32 states = in_heap(data) ? rd32(data + 0x88) : 0;
    u32 wait = in_heap(states) ? rd32(states + 4) : 0;
    u32 state = in_heap(wait) ? rd32(wait + 4) : 0;
    return in_heap(state) && rd32(state) == WAIT_STATE_VT ? state : 0;
}

static void deaths_frame(Cpu* cpu) {
    static u64 last;
    u64 now = sched_now_ns();
    if (now - last < 10000000ull) return;   // once a frame (the stick hook runs once per player)
    last = now;
    unsigned revive_pressed = revive_a_held & ~revive_a_previous;
    revive_a_previous = revive_a_held;
    if (deaths_scene != COURSE_ID) {
        deaths_scene = COURSE_ID;
        deaths_armed = 0;
        memset(down, 0, sizeof down);
        memset(left_behind, 0, sizeof left_behind);
        wait_state[0] = player_wait_state(mario);
        wait_state[1] = player_wait_state(luigi);
        memset(area_death, 0, sizeof area_death);
        memset(judged_state, 0, sizeof judged_state);
        both_down = 0;
        last_death_player = 0;
    }
    for (int i = 0; i < 2; i++) {
        if (wait_state[i]) continue;
        u32 state = player_state(i ? luigi : mario);
        if (in_heap(state) && rd32(state) == WAIT_STATE_VT) wait_state[i] = state;
    }
    if (!deaths_armed) {
        if (course_entrance) {
            memset(area_death, 0, sizeof area_death);
            return;
        }
        deaths_armed = 1;
        if (trace_positions) {
            u32 record = active_save_record();
            if (record) msr_receipt("2P test: shared lives at %08X = %d", record + SAVE_LIVES, (s16)rd16(record + SAVE_LIVES));
        }
    }
    if (both_down) return;   // the game's own miss sequence, then the course made again
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario;
        if (player_parked(actor) || down[i] || !(player_dead(cpu, actor) || area_death[i])) {
            area_death[i] = 0;
            continue;
        }
        area_death[i] = 0;
        down[i] = 1;
        remove_propeller_box(cpu, actor, 0);
        player_contact_enabled(cpu, actor, 0);
        down_at[i] = now;
        both_down = down[!i];
        if (both_down) {
            last_death_player = actor;
            camera_leader = actor;
            memset(frame_shift, 0, sizeof frame_shift);
            frame_back = 0;
            if (trace_positions) msr_receipt("2P test: the miss camera follows %s at %.2fs", player_name(actor), now / 1e9);
        }
        if (!both_down) { lose_life(cpu); star_end(i); }
        msr_receipt("2P: %s is down at %.2fs%s", player_name(actor), now / 1e9, both_down ? " (both down)" : "");
    }
    if (both_down) return;
    u32 lost = pending_lost_player;
    pending_lost_player = 0;
    if (lost && leader_scene == COURSE_ID && !pipe_rider && !goal_in_progress() && !rainbow_active() &&
        player_alive(cpu, lost) && player_alive(cpu, other_player(lost))) {
        int i = lost == luigi;
        if (rd32(lost + PLAYER_BOUND_SENSOR)) {
            Cpu guest = *cpu;
            guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
            guest.r[0] = lost;
            guest.r[14] = 0;
            msr_call_indirect(&guest, rd32(PLAYER_VTABLE + 0x6c));
        }
        down[i] = left_behind[i] = 1;
        remove_propeller_box(cpu, lost, 0);
        down_at[i] = now;
        revive_visibility(cpu, lost, 0);
        player_contact_enabled(cpu, lost, 0);
        msr_receipt("2P: %s fell behind at %.2fs and can rejoin with A after the wait", player_name(lost), now / 1e9);
    }
    int ready = revive_ready(now);
    if (telescope_has_camera(now)) {
        if (ready >= 0) telescope.revive_pressed |= revive_pressed & (1u << ready);
        revive_pressed = 0;
    } else {
        if (telescope.course == COURSE_ID) revive_pressed |= telescope.revive_pressed;
        telescope.revive_pressed = 0;
    }
    for (int i = 0; i < 2; i++) {
        u32 actor = i ? luigi : mario, other = i ? mario : luigi;
        if (down[i]) star_end(i);   // again while down (it does nothing once the star is past 15)
        if (ready != i || !(revive_pressed & (1u << i))) continue;
        float p[3];
        u32 controller = rd32(actor + PLAYER_CLIMB_CONTROLLER);
        if (!in_heap(controller) || !player_position(other, p)) continue;
        if (!left_behind[i]) make_big(cpu, actor);
        if (wait_state[i] && player_state(actor) != wait_state[i]) set_player_state(actor, wait_state[i] + 0xC);
        // Wait for the native landing hold before placing the new model at ground height.
        p[0] += 70.0f;
        revive_visibility(cpu, actor, 0);
        down[i] = 0;
        left_behind[i] = 0;
        revive_arrival[i].course = COURSE_ID;
        revive_arrival[i].requested = now;
        revive_arrival[i].started = 0;
        memcpy(revive_arrival[i].landing, p, sizeof p);
        revive_arrival_hold(cpu, actor, 0);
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
// With both banks loaded, Luigi's start info acts only for the player who is Luigi.
enum { VOICE_BANK_MARIO = 0x3000000, VOICE_BANK_LUIGI = 0x3000001, LUIGI_START_INFO = 0x41E270,
       MARIO_START_INFO = 0x3E2700, BANK_LOAD = 0x1DF520, LUIGI_VOICE_FN = 0x2F5470,
       VOICE_PLAYER = 0x4000000, SMALL_FORM = 1, SEQ_SOUND_VT = 0x3D8DC0,
       SEQ_PLAYER = 0xF4, SEQ_PLAYER_VT = 0x3D8FFC, SEQ_GLOBAL_FORM = 0x425C28 };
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
    // A gameplay request's source is the actor's sound keeper +0xD00.
    if (!in_heap(actor)) return 0;
    return rd32(actor + 0x5C0) + 0xD00u == keeper_part || rd32(actor + 0x5AC) + 0xD00u == keeper_part;
}

static u32 demo_model(u32 demo) {
    if (!in_heap(demo)) return 0;
    if (!rd8(demo + 0x85)) return rd32(demo + 0x3c);
    u32 holder = rd32(demo + 0x40);
    if (!in_heap(holder)) return 0;
    u32 form = rd32(holder + 0x2c);
    return form < 7 ? rd32(holder + 0x10 + 4 * form) : 0;
}

static int owns_model_sound(u32 model, u32 keeper_part) {
    // Each form's model has an animation sound keeper with a list of its emitters.
    u32 events = in_heap(model) ? rd32(model + 0x38) : 0;
    u32 list = in_heap(events) ? rd32(events + 8) : 0;
    if (!in_heap(list)) return 0;
    u32 count = rd32(list + 4), entries = rd32(list + 8);
    if (!in_heap(entries) || count > rd32(list) || count > (0x18000000u - entries) / 4) return 0;
    for (u32 k = 0; k < count; k++) {
        u32 emitter = rd32(entries + 4 * k);
        if (in_heap(emitter) && rd32(emitter) == keeper_part) return 1;
    }
    return 0;
}

static int owns_course_voice(u32 actor, u32 keeper) {
    u32 holder = player_model_holder(actor);
    if (!holder) return 0;
    for (u32 form = 0; form < 7; form++)
        if (owns_model_sound(rd32(holder + 0x10 + 4 * form), keeper)) return 1;
    return 0;
}

struct VoiceOwner {
    int player;
    int form;
};

static struct VoiceOwner map_voice_owner(u32 keeper);

static int course_voice_form(u32 actor) {
    u32 data = rd32(actor + 0x74);
    u32 holder = in_heap(data) ? rd32(data + 0x40) : 0;
    u32 form = in_heap(holder) ? rd32(holder) : ~0u;
    return form <= 6 ? (int)form : -1;
}

static struct VoiceOwner voice_owner(u32 request) {
    u32 keeper = in_heap(request) ? rd32(request + 0x10) : 0;
    if (in_heap(keeper)) {
        if (rd32(request + 0x1c) == VOICE_PLAYER) {
            struct VoiceOwner owner = map_voice_owner(keeper);
            if (owner.player) return owner;
        }
        if (msr_coop_has_players()) {
            if (owns_sound(mario, keeper)) return (struct VoiceOwner){1, course_voice_form(mario)};
            if (owns_sound(luigi, keeper)) return (struct VoiceOwner){2, course_voice_form(luigi)};
            if (rd32(request + 0x1c) == VOICE_PLAYER) {
                if (owns_course_voice(mario, keeper)) return (struct VoiceOwner){1, course_voice_form(mario)};
                if (owns_course_voice(luigi, keeper)) return (struct VoiceOwner){2, course_voice_form(luigi)};
            }
        }
        if (demo_two && demo_scene == msr_scene_changes) {
            int first = demo_story_cast && game_plays_luigi() ? 2 : 1;
            if (owns_model_sound(demo_model(demo_one), keeper)) return (struct VoiceOwner){first, (int)rd32(demo_one + 0x80)};
            if (owns_model_sound(demo_model(demo_two), keeper)) return (struct VoiceOwner){3 - first, (int)rd32(demo_two + 0x80)};
        }
        if (game_over_two && game_over_scene == msr_scene_changes) {
            if (owns_model_sound(demo_model(game_over_one), keeper)) return (struct VoiceOwner){1, (int)rd32(game_over_one + 0x80)};
            if (owns_model_sound(demo_model(game_over_two), keeper)) return (struct VoiceOwner){2, (int)rd32(game_over_two + 0x80)};
        }
    }
    return (struct VoiceOwner){0, -1};
}

// Called on the sound thread at 0x3448C8 (Luigi's start info, r1 the sound's request): whether
// the start info goes on as the game's (sending the sound to Luigi's bank).
int msr_coop_voice_start(u32 request) {
    if (!voice_ready || !test_enabled()) return 1;
    struct VoiceOwner owner = voice_owner(request);
    int luigi_voice = game_plays_luigi() != (owner.player == 2);
    static unsigned logged;
    if (trace_positions && owner.player && rd32(request + 0x1c) == VOICE_PLAYER && logged < 24) {
        logged++;
        msr_receipt("2P test: sound %08X of player %d at %.2fs: %s voice, form %d",
                    rd32(request + 0x18), owner.player, sched_now_ns() / 1e9, luigi_voice ? "Luigi's" : "Mario's", owner.form);
    }
    return luigi_voice;
}

// Voice sequences read global variable 0 to choose the small-form pitch. Record each speaker's
// form when the game hands off its sound, then override only reads of that variable.
// The sequence pool uses a 0x4C4 stride, so these slots distinguish its live sequence players.
enum { VOICE_FORM_SLOTS = 128 };
static _Atomic u32 voice_forms[VOICE_FORM_SLOTS];

static _Atomic u32* voice_form_slot(u32 sequence) {
    return &voice_forms[(sequence >> 2) % VOICE_FORM_SLOTS];
}

void msr_coop_voice_sequence_start(u32 sound) {
    if (!voice_ready || rd32(sound + 0x30) != VOICE_PLAYER) return;
    struct VoiceOwner owner = voice_owner(sound + 0x14);
    if (owner.form < 0) return;
    u32 handle = rd32(sound + 0x20);
    u32 native = in_heap(handle) ? rd32(handle + 4) : 0;
    u32 sequence = native + SEQ_PLAYER;
    if (!in_heap(native) || rd32(native) != SEQ_SOUND_VT || rd32(sequence) != SEQ_PLAYER_VT) return;
    // The guest pointer is four-byte aligned. Its low bits encode a normal or small voice.
    atomic_store_explicit(voice_form_slot(sequence), sequence | (owner.form == SMALL_FORM ? 2u : 1u), memory_order_relaxed);
    static unsigned logged;
    if (trace_positions && logged++ < 24)
        msr_receipt("2P test: voice sequence %08X for player %d, form %d", sequence, owner.player, owner.form);
}

void msr_coop_voice_sequence_reset(u32 sequence) {
    _Atomic u32* slot = voice_form_slot(sequence);
    u32 tag = atomic_load_explicit(slot, memory_order_relaxed);
    if ((tag & ~3u) == sequence)
        atomic_compare_exchange_strong_explicit(slot, &tag, 0, memory_order_relaxed, memory_order_relaxed);
}

int msr_coop_voice_sequence_form(u32 sequence) {
    u32 tag = atomic_load_explicit(voice_form_slot(sequence), memory_order_relaxed);
    if ((tag & ~3u) != sequence || !(tag & 3u)) return -1;
    int small = (int)(tag & 3u) - 1;
    static unsigned logged;
    if (trace_positions && logged++ < 24)
        msr_receipt("2P test: voice sequence %08X at %.2fs reads form %d (global %d)",
                    sequence, sched_now_ns() / 1e9, small, (s16)rd16(SEQ_GLOBAL_FORM));
    return small;
}

u32 msr_coop_voice_sequence_variable(u32 sequence, u32 variable, u32 value) {
    if (variable != SEQ_GLOBAL_FORM) return value;
    int small = msr_coop_voice_sequence_form(sequence);
    return small < 0 ? value : (u32)small;
}
// The lives icon: the counters write their lives through 0x26C3CC (layout, pane, lives, head),
// "%c@%d" in the picture font: the head ('S' Mario, 'T' Luigi), the cross, the count. Shared lives
// belong to neither brother, and the picture font has no 1-Up mushroom: in co-op the head is a
// space (blank, the layout unchanged). Pre-patch at 0x26C3F4, where r2 is the head.
u32 msr_coop_lives_icon(u32 head) {
    return test_enabled() && (head == 'S' || head == 'T') ? ' ' : head;
}

static u32 appeared_powerup;

void msr_coop_item_spawned(u32 item) {   // 0x2805B0, every item's appear
    if (in_heap(item) && msr_coop_has_players()) appeared_powerup = item;
}

// Invoke only the native item birth twice. The block's state, roulette preview and
// completion effects run once. Each pending pair keeps its own positions and timing.
enum {
    ITEM_MUSHROOM = 0x0D, ITEM_UPGRADE_FIRST = 0x0F, ITEM_UPGRADE_LAST = 0x16,
    ITEM_STAR = 0x17, ITEM_ASSIST_LEAF = 0x1B, ITEM_BOX_HOLDER = ~0u,
    ITEM_BOX_PENDING = 16
};
#define SECOND_ITEM_DELAY_NS 200000000ull
#define SPLIT_START_NS 150000000ull
#define SPLIT_LENGTH_NS 350000000ull
#define SPLIT_SIDE 80.0f
typedef struct {
    u32 source, birth, mushroom_birth, type;
    u32 player[2], item[2];
    float position[3], direction[4];
    float split_dir[2], split_done[2];
    u64 due, split_from;
} ItemBoxDrop;
static ItemBoxDrop box_drops[ITEM_BOX_PENDING];
static unsigned box_course = ~0u;
static u32 item_box_form = ~0u;

static int item_box_upgrade(u32 type) {
    return type >= ITEM_UPGRADE_FIRST && type <= ITEM_UPGRADE_LAST;
}

static u32 item_box_player_form(u32 player) {
    u32 form = player_form_holder(player);
    return in_heap(form) ? rd32(form) : ~0u;
}

u32 msr_coop_item_box_form(u32 original) {
    return item_box_form == ~0u ? original : item_box_form;
}

void msr_coop_item_box_register(Cpu* cpu, u32 block, u32 placement, u32 type) {
    if (!test_enabled()) return;
    // The adaptive Fire Flower, Super Leaf and Boomerang Flower already
    // register both native pools. Fixed upgrade blocks need a mushroom entry.
    if (type == ITEM_BOX_HOLDER) {
        if (rd32(cpu->r[13] + 8) != 3) return;   // this roulette omits mushrooms
    } else if (!item_box_upgrade(type) || type == 0x0Fu || type == 0x11u || type == 0x15u) {
        return;
    }
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = block;
    guest.r[1] = placement;
    guest.r[2] = ITEM_MUSHROOM;
    msr_call_indirect(&guest, 0x11BA78u);
}

static u32 item_box_birth(Cpu* cpu, const ItemBoxDrop* drop, int slot) {
    u32 player = drop->player[slot];
    u32 type = drop->type;
    u32 birth = drop->birth;
    item_box_form = item_box_player_form(player);
    if (item_box_form == 1) {
        if (item_box_upgrade(type)) type = ITEM_MUSHROOM;
        if (drop->mushroom_birth) birth = drop->mushroom_birth;
    }

    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    u32 position = guest.r[13], direction = position + 16;
    memcpy(g_mem + position, drop->position, sizeof drop->position);
    memcpy(g_mem + direction, drop->direction, sizeof drop->direction);
    if (type == ITEM_BOX_HOLDER) {
        guest.r[0] = drop->source;
        guest.r[1] = position;
        guest.r[2] = direction;
    } else {
        guest.r[0] = type;
        guest.r[1] = drop->source;
        guest.r[2] = position;
        guest.r[3] = direction;
    }
    appeared_powerup = 0;
    msr_call_indirect(&guest, birth);
    item_box_form = ~0u;
    u32 item = appeared_powerup;
    if (trace_positions && item)
        msr_receipt("2P test: item box %08X spawned %08X (vtable %08X) using %s's form %u at %.2fs",
                    drop->source, item, rd32(item), player_name(player), item_box_player_form(player),
                    sched_now_ns() / 1e9);
    return item;
}

int msr_coop_item_box_drop(Cpu* cpu, u32 birth, int holder, u32 mushroom_birth) {
    if (!msr_coop_has_players()) return 0;
    u32 type = holder ? ITEM_BOX_HOLDER : cpu->r[0];
    if (!holder && type != ITEM_MUSHROOM && !item_box_upgrade(type) &&
        type != ITEM_STAR && type != ITEM_ASSIST_LEAF) return 0;
    int one = player_alive(NULL, mario), two = player_alive(NULL, luigi);
    if (!one && !two) return 0;

    ItemBoxDrop drop = {
        .source = cpu->r[holder ? 0 : 1], .birth = birth, .mushroom_birth = mushroom_birth, .type = type,
        .player = {one ? mario : luigi, one && two ? luigi : 0},
        .split_dir = {-view_z, view_x},
        .due = sched_now_ns() + SECOND_ITEM_DELAY_NS,
    };
    memcpy(drop.position, g_mem + cpu->r[holder ? 1 : 2], sizeof drop.position);
    memcpy(drop.direction, g_mem + cpu->r[holder ? 2 : 3], sizeof drop.direction);
    drop.item[0] = item_box_birth(cpu, &drop, 0);
    if (!drop.player[1]) return 1;
    if (box_course != COURSE_ID) {
        memset(box_drops, 0, sizeof box_drops);
        box_course = COURSE_ID;
    }
    for (int i = 0; i < ITEM_BOX_PENDING; ++i) {
        if (box_drops[i].source) continue;
        box_drops[i] = drop;
        return 1;
    }
    item_box_birth(cpu, &drop, 1);
    return 1;
}

// Keep the AssistItem pool large enough for the two Invincibility Leaves.
u32 msr_coop_assist_capacity(Cpu* cpu, u32 pool, u32 capacity) {
    if (!test_enabled() || !capacity || capacity > 1024) return capacity;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = capacity * 2 * sizeof(u32);
    F_002932A8(&guest);
    if (!in_heap(guest.r[0])) return capacity;
    wr32(pool + 8, guest.r[0]);
    wr32(pool + 4, capacity * 2);
    return capacity * 2;
}

static void item_box_split(ItemBoxDrop* drop, u64 now) {
    if (now < drop->split_from) return;
    float t = fminf(1.0f, (float)(now - drop->split_from) / SPLIT_LENGTH_NS);
    float eased = t * t * (3 - 2 * t);
    for (int i = 0; i < 2; ++i) {
        u32 item = drop->item[i];
        if (!item || g_mem[item + 0x54]) continue;
        u32 pose = rd32(item + 0x14);
        if (!in_heap(pose)) continue;
        float target = (i ? SPLIT_SIDE : -SPLIT_SIDE) * eased;
        float step = target - drop->split_done[i], position[3];
        memcpy(position, g_mem + pose + 4, sizeof position);
        position[0] += drop->split_dir[0] * step;
        position[2] += drop->split_dir[1] * step;
        memcpy(g_mem + pose + 4, position, sizeof position);
        drop->split_done[i] = target;
    }
    if (t >= 1.0f) drop->source = 0;
}

static void items_frame(Cpu* cpu) {
    if (box_course != COURSE_ID) return;
    u64 now = sched_now_ns();
    for (int i = 0; i < ITEM_BOX_PENDING; ++i) {
        ItemBoxDrop* drop = &box_drops[i];
        if (!drop->source) continue;
        if (drop->split_from) {
            item_box_split(drop, now);
        } else if (now >= drop->due) {
            if (player_alive(NULL, drop->player[1]))
                drop->item[1] = item_box_birth(cpu, drop, 1);
            if (!drop->item[1] || drop->item[1] == drop->item[0]) drop->source = 0;
            else drop->split_from = now + SPLIT_START_NS;
        }
    }
}

// Propeller boxes are wearable actors. Make a second native actor alongside
// each stage placement and each hidden pickup owned by a question block.
enum { PROPELLER_BOX_VT = 0x3C9364, PROPELLER_PARTNER = 0x7C, PROPELLER_STRIDE = 0x80 };
#define PROPELLER_BOX_SPACING 120.0f

// The wearable item manager stores the active propeller box's hit sensor in
// slot zero. Follow the equipped box back to its owner sensor and let the
// native removal routine clear both flight state and the box attachment.
void F_00225BD8(Cpu* c);
static void remove_propeller_box(Cpu* cpu, u32 actor, int at_goal) {
    u32 player_data = rd32(actor + 0x74);
    u32 items = in_heap(player_data) ? rd32(player_data + 0xAC) : 0;
    if (!in_heap(items) || rd32(items) != 0x3D0968u || !(rd32(items + 4) & 1u)) return;
    u32 slots = rd32(items + 0x10);
    u32 sensor = in_heap(slots) ? rd32(slots) : 0;
    u32 box = in_heap(sensor) ? rd32(sensor + HIT_SENSOR_ACTOR) : 0;
    if (!in_heap(box) || rd32(box) != PROPELLER_BOX_VT) return;
    u32 owner = rd32(box + 0x60);
    if (!in_heap(owner) || rd32(owner + HIT_SENSOR_ACTOR) != actor) return;

    // The native removal wrapper clears the flight action before dispatching
    // the item's removal message through the wearable manager.
    u32 action = rd32(actor + 0xA4);
    if (!in_heap(action)) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = action;
    guest.r[14] = 0;
    msr_call_indirect(&guest, rd32(rd32(action) + 0x20));
    guest.r[0] = items;
    guest.r[1] = guest.r[13];
    wr32(guest.r[1], 0);   // propeller box slot
    guest.r[2] = (u32)at_goal;
    guest.r[3] = 0;
    guest.r[14] = 0;
    F_00225BD8(&guest);
    if (trace_positions && !(rd32(items + 4) & 1u))
        msr_receipt("2P test: %s lost their propeller box %s at %.2fs",
                    player_name(actor), at_goal ? "at the goal" : "before rejoining", sched_now_ns() / 1e9);
}
void F_001534E8(Cpu* c);
void F_001529A0(Cpu* c);
void F_00152ACC(Cpu* c);
void F_0027D0D8(Cpu* c);
void F_0027F38C(Cpu* c);
void F_0026E72C(Cpu* c);
void F_0026E814(Cpu* c);

u32 msr_coop_propeller_size(u32 size) {
    return test_enabled() ? 2 * PROPELLER_STRIDE : size;
}

static u32 propeller_partner(u32 box) {
    if (!test_enabled() || !in_heap(box) || rd32(box) != PROPELLER_BOX_VT) return 0;
    u32 partner = rd32(box + PROPELLER_PARTNER);
    return partner == box + PROPELLER_STRIDE && in_heap(partner) && rd32(partner) == PROPELLER_BOX_VT ? partner : 0;
}

void msr_coop_propeller_construct(Cpu* cpu, u32 box, u32 name) {
    if (!test_enabled() || !in_heap(box) || rd32(box) != PROPELLER_BOX_VT) return;
    Cpu guest = *cpu;
    u32 partner = box + PROPELLER_STRIDE;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = partner;
    guest.r[1] = name;
    guest.r[14] = 0;
    F_001534E8(&guest);
    wr32(partner + PROPELLER_PARTNER, 0);
    wr32(box + PROPELLER_PARTNER, partner);
}

static void place_propeller_partner(Cpu* guest, u32 box, u32 partner, const char* event) {
    float pos[3], right[3];
    if (!player_position(box, pos)) return;
    u32 vector = guest->r[13] + 0x100u;
    guest->r[0] = vector;
    guest->r[1] = box;
    guest->r[14] = 0;
    F_0027D0D8(guest);   // Native right vector from the box's placement.
    memcpy(right, g_mem + vector, sizeof right);
    right[1] = 0.0f;
    if (!normalize3(right)) return;
    pos[0] += PROPELLER_BOX_SPACING * right[0];
    pos[2] += PROPELLER_BOX_SPACING * right[2];
    memcpy(g_mem + vector, pos, sizeof pos);
    guest->r[0] = partner;
    guest->r[1] = vector;
    guest->r[14] = 0;
    F_0027F38C(guest);
    if (trace_positions)
        msr_receipt("2P test: propeller boxes %08X and %08X %s, partner at %.1f %.1f %.1f",
                    box, partner, event, pos[0], pos[1], pos[2]);
}

void msr_coop_propeller_init(Cpu* cpu, u32 box, u32 args) {
    u32 partner = propeller_partner(box);
    if (!partner) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = partner;
    guest.r[1] = args;
    guest.r[14] = 0;
    F_001529A0(&guest);
    if (rd32(rd32(args))) place_propeller_partner(&guest, box, partner, "placed");
}

void msr_coop_propeller_appear(Cpu* cpu, u32 box) {
    u32 partner = propeller_partner(box);
    if (!partner || !rd32(partner + 0x78) || rd32(partner + 0x60)) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = box;
    guest.r[14] = 0;
    F_0026E72C(&guest);
    guest.r[1] = guest.r[0];
    guest.r[0] = partner;
    guest.r[14] = 0;
    F_0026E814(&guest);
    place_propeller_partner(&guest, box, partner, "released");
    guest.r[0] = partner;
    guest.r[14] = 0;
    F_00152ACC(&guest);
}

void msr_coop_propeller_collected(u32 box, u32 sensor) {
    if (!trace_positions || !msr_coop_has_players() || !in_heap(sensor)) return;
    u32 actor = rd32(sensor + HIT_SENSOR_ACTOR);
    if (actor == mario || actor == luigi)
        msr_receipt("2P test: %s picked up propeller box %08X", player_name(actor), box);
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
static u32 reserve_recipient;
static Cpu* reserve_drop_cpu;

// Keep nearest-player targeting inside the actor's native movement and control callbacks.
enum { KINOPIO_VTABLE = 0x3D36A0, NPC_SENSOR_TYPE = 2 };

// Animated NPC variants use the native Npc sensor category. Some Toad
// placements have their sensors disabled until the scene introduces them.
static int npc_target_kind(u32 actor, u32 vtable) {
    if (vtable == KINOPIO_VTABLE) return 1;
    u32 keeper = rd32(actor + 0x30);
    if (!in_heap(keeper)) return 0;
    u32 count = rd32(keeper + 4), sensors = rd32(keeper + 8);
    if (count > 32 || !in_heap(sensors)) return 0;
    for (u32 i = 0; i < count; i++) {
        u32 sensor = rd32(sensors + i * 4);
        if (in_heap(sensor) && rd32(sensor + HIT_SENSOR_ACTOR) == actor &&
            rd32(sensor + 4) == NPC_SENSOR_TYPE) return 2;
    }
    return 0;
}

static int actor_targets_player(u32 vtable) {
    switch (vtable) {
    case 0x3D2CE8: case 0x3C49E0: case 0x3CC010: case 0x3C64C8: case 0x3C4D50: // Goombas
    case 0x3C47D0: case 0x3C7BA8: case 0x3D4018: case 0x3D2434: case 0x3D3018: case 0x3D2BB4:
    case 0x3C4C58: case 0x3C747C: case 0x3D512C: case 0x3D2F68: case 0x3C53C8: case 0x3C6B44:
    case 0x3D2C4C: case 0x3C71C8: case 0x3D4200: case 0x3CC998: case 0x3D2304: case 0x3D30B0:
    case 0x3D27E4: case 0x3D1CB4: case 0x3D3C90: case 0x3D3330: case 0x3D29AC: case 0x3C45B0:
    case 0x3C4710: case 0x3C6F90: case 0x3D2B04: case 0x3D208C: case 0x3D3738: case 0x3D1D4C:
    case 0x3D52F4: case 0x3D538C: case 0x3D3AC8: case 0x3D5784: case 0x3D3148: case 0x3D31E0:
    case 0x3C5860: case 0x3D287C: case 0x3D24EC: case 0x3D2E38: case 0x3C58F8:
        return 1;
    default:
        return 0;
    }
}

static u32 actor_target;
static Cpu* actor_target_cpu;
static int targeting_npc;

// The original getter returns the single physics table chosen when Player 1 was created.
// Use the other brother's native table for the second player's own update and initialization.
u32 msr_coop_player_two_physics(Cpu* cpu) {
    if (cpu != player_two_cpu) return 0;
    u32 table = p1_is_luigi ? 0x3EFF50u : 0x3EFF54u;
    return rd32(table) ? table : 0;
}

static void player_two_step(Cpu* cpu, u32 method) {
    Cpu* previous = player_two_cpu;
    player_two_cpu = cpu;
    msr_call_indirect(cpu, method);
    player_two_cpu = previous;
}

int msr_coop_player_movement(Cpu* cpu, u32 actor) {
    if (!msr_coop_has_players()) return 0;
    if (player_parked(actor)) {
        cpu->pc = cpu->r[14];
        return 1;
    }
    if (actor != luigi || player_two_cpu == cpu) return 0;
    player_two_step(cpu, 0x1326FCu);
    return 1;
}

static atomic_uint second_pad_actions;
static u32 second_pad_held, second_pad_pressed;

void msr_coop_set_second_pad_buttons(u32 actions) {
    atomic_store_explicit(&second_pad_actions, actions, memory_order_relaxed);
}

void msr_coop_latch_second_pad_buttons(u32 controller) {
    // Advance the second pad's edge detector on the native CTR controller's update.
    if (rd32(controller) != 0x3D97E4u) return;
    u32 buttons = atomic_load_explicit(&second_pad_actions, memory_order_relaxed);
    u32 held = (buttons & 3u) | ((buttons & 0xCu) << 1) |
               ((buttons & 0x100u) << 6) | ((buttons & 0x200u) << 4) | ((buttons & 0xC00u) >> 7);
    if (msr_luigi_circle_y > 75) held |= 0x100000u;
    if (msr_luigi_circle_y < -75) held |= 0x200000u;
    if (msr_luigi_circle_x < -75) held |= 0x400000u;
    if (msr_luigi_circle_x > 75) held |= 0x800000u;
    second_pad_pressed = held & ~second_pad_held;
    second_pad_held = held;
}

u32 msr_coop_second_pad_buttons(Cpu* cpu, u32 slot, u32 fallback, int pressed) {
    if (slot) return fallback;
    int use_second = cpu == telescope_input_cpu;
#ifdef __SWITCH__
    use_second |= cpu == player_two_cpu || cpu == luigi_tree_input;
#endif
    return use_second ? (pressed ? second_pad_pressed : second_pad_held) : fallback;
}

int msr_coop_actor_step(Cpu* cpu, u32 actor, u32 method, u32 resume) {
    if (msr_coop_has_players() && (player_parked(actor) || (deaths_scene == COURSE_ID &&
        ((actor == mario && left_behind[0]) || (actor == luigi && left_behind[1]))))) {
        cpu->r[14] = cpu->pc = resume;
        return 1;
    }
    if (msr_coop_has_players() && actor == luigi) {
        cpu->r[14] = resume;
        player_two_step(cpu, method);
        return 1;
    }
    if (!msr_coop_has_players() || !in_heap(actor)) return 0;
    u32 vtable = rd32(actor);
    int enemy = actor_targets_player(vtable);
    int npc = enemy ? 0 : npc_target_kind(actor, vtable);
    if (!enemy && !npc) return 0;
    float pos[3], one[3], two[3];
    if (!player_position(actor, pos)) return 0;
    int first = player_alive(NULL, mario) && player_position(mario, one);
    int second = player_alive(NULL, luigi) && player_position(luigi, two);
    if (!first && !second) return 0;
    u32 previous = actor_target;
    Cpu* previous_thread = actor_target_cpu;
    int previous_npc = targeting_npc;
    actor_target_cpu = cpu;
    targeting_npc = npc;
    actor_target = second && (!first || distance_sq(two, pos) < distance_sq(one, pos)) ? luigi : mario;
    cpu->r[14] = resume;
    msr_call_indirect(cpu, method);
    actor_target = previous;
    actor_target_cpu = previous_thread;
    targeting_npc = previous_npc;
    return 1;
}

// GhostPlayer owns a native 30-sample position and animation history. Keep the scene's
// registered recorder for player one and run a second history alongside it for player two.
enum {
    COSMIC_VT = 0x3C6040, COSMIC_RECORDER_VT = 0x3CE760, COSMIC_RECORDER_SLOT = 0x14,
    COSMIC_RECORDER_SIZE = 0x20, COSMIC_DELAY = 30,
    COSMIC_IDLE_STATE = 0x3F0EF4, COSMIC_HIDE_ACTION = 0x3B1178,
    COSMIC_IS_HIDDEN = 0x59, COSMIC_INVULNERABLE = 0x69,
};
static struct {
    unsigned scene;
    u32 ghost[2], history[2];
    int suspended[2], building;
    Cpu* recording_cpu;
    u32 recording_owner;
} cosmic;

void F_00276588(Cpu* c);
void F_00396434(Cpu* c);
void F_0012C6EC(Cpu* c);
void F_0018D398(Cpu* c);
void F_0018D638(Cpu* c);
void F_0027F23C(Cpu* c);
void F_0027AE7C(Cpu* c);
void F_00280608(Cpu* c);
static u32 tree_contact_player(u32 sender);

static int cosmic_index(u32 ghost) {
    if (!ghost || cosmic.scene != msr_scene_changes) return -1;
    if (ghost == cosmic.ghost[0]) return 0;
    if (ghost == cosmic.ghost[1]) return 1;
    return -1;
}

// Capture Luigi's native small form before the course initializes its
// clones. Its archive can be loaded earlier when Luigi is player one.
enum { COSMIC_LUIGI_MESH = 0x3DFBBD };
static u32 cosmic_luigi_model;
static unsigned cosmic_luigi_scene;

void msr_coop_cosmic_note_model(u32 wrapper) {
    if (!test_enabled() || !in_heap(wrapper) ||
        rd32(wrapper + 4) != COSMIC_LUIGI_MESH) return;
    u32 core = rd32(wrapper);
    if (!in_heap(core)) return;
    u32 model = rd32(core + 0xc);
    if (!in_heap(model) || rd32(model + 4) != 0x4C444D43u) return;
    cosmic_luigi_model = model;
    cosmic_luigi_scene = msr_scene_changes;
}

// CGFX model offsets are relative to the address of the offset itself.
static u32 cgfx_ref(u32 field) {
    u32 relative = rd32(field);
    return relative ? field + relative : 0;
}

static void cgfx_set_ref(u32 field, u32 target) {
    wr32(field, target ? target - field : 0);
}

static struct {
    unsigned scene;
    u32 source_vertices, source_indices;
    u32 vertices, indices;
} cosmic_eye_draw;

int msr_coop_cosmic_eye_buffers(u32 vertices, u32 indices, u32* eye_vertices, u32* eye_indices) {
    if (!cosmic_eye_draw.vertices || cosmic_eye_draw.scene != msr_scene_changes ||
        vertices != cosmic_eye_draw.source_vertices || indices != cosmic_eye_draw.source_indices) return 0;
    *eye_vertices = cosmic_eye_draw.vertices;
    *eye_indices = cosmic_eye_draw.indices;
    return 1;
}

// Keep Luigi's mesh and skeleton and give this instance the native clone materials.
static u32 cosmic_purple_model(Cpu* cpu, u32 model, u32 ghost_model, u32* group_name) {
    static const char clone_group[] = "LuigiCosmicClone";
    enum {
        CMDL_HEADER_SIZE = 0xe4, MESH_COUNT = 0xb4, MESH_TABLE = 0xb8,
        MESH_SIZE = 0x88, MESH_SHAPE = 0x18, MESH_MATERIAL = 0x1c, MESH_OWNER = 0x20,
        MATERIAL_COUNT = 0xbc, MATERIAL_DICTIONARY = 0xc0, SHAPE_COUNT = 0xc4, SHAPE_TABLE = 0xc8,
        SHAPE_HEADER_SIZE = 0x44, SHAPE_GROUP_COUNT = 0x2c, SHAPE_GROUP_TABLE = 0x30,
        SHAPE_STREAM_COUNT = 0x38, SHAPE_STREAM_TABLE = 0x3c,
        GROUP_SIZE = 0x14, GROUP_BONES = 4, GROUP_FACE_COUNT = 0xc, GROUP_FACE_TABLE = 0x10,
        FACE_INDEX_TABLE = 4, INDEX_DATA_SIZE = 8,
        INDEX_DATA = 0xc, INDEX_GPU_ADDRESS = 0x20,
        STREAM_DATA_SIZE = 0x14, STREAM_DATA = 0x18,
        STREAM_GPU_ADDRESS = 0x1c, STREAM_STRIDE = 0x24,
        EYE_STREAM_COUNT = 2, EYE_VERTEX_STRIDE = 0x28, GHOST_VERTEX_STRIDE = 0x20,
        EYE_COLOR_OFFSET = 0x20, EYE_BONE_OFFSET = 0x24, EYE_HEAD_BONE = 19, EYE_HEAD_PALETTE_INDEX = 1,
        DICT_ROOT_SIZE = 0x1c, DICT_ENTRY_SIZE = 0x10, DICT_ENTRY_VALUE = 0xc,
        LUIGI_MATERIAL_COUNT = 5, LUIGI_EYE = 2, LUIGI_SHAPE_COUNT = 6, LUIGI_EYE_SHAPE = 3,
        GHOST_MATERIAL_COUNT = 2, GHOST_EYE = 1,
    };
    if (!in_heap(ghost_model) || rd32(ghost_model + 4) != 0x4C444D43u ||
        rd32(ghost_model + MATERIAL_COUNT) != GHOST_MATERIAL_COUNT ||
        rd32(model + MATERIAL_COUNT) != LUIGI_MATERIAL_COUNT) return 0;
    u32 dict = cgfx_ref(model + MATERIAL_DICTIONARY);
    u32 ghost_dict = cgfx_ref(ghost_model + MATERIAL_DICTIONARY);
    if (!in_heap(dict) || rd32(dict) != 0x54434944u || rd32(dict + 8) != LUIGI_MATERIAL_COUNT ||
        !in_heap(ghost_dict) || rd32(ghost_dict) != 0x54434944u ||
        rd32(ghost_dict + 8) != GHOST_MATERIAL_COUNT) return 0;

    u32 ghost_material[GHOST_MATERIAL_COUNT];
    for (unsigned i = 0; i < GHOST_MATERIAL_COUNT; i++) {
        u32 entry = ghost_dict + DICT_ROOT_SIZE + i * DICT_ENTRY_SIZE + DICT_ENTRY_VALUE;
        ghost_material[i] = cgfx_ref(entry);
        if (!in_heap(ghost_material[i]) || rd32(ghost_material[i] + 4) != 0x424F544Du) return 0;
    }

    u32 meshes = cgfx_ref(model + MESH_TABLE);
    u32 shapes = cgfx_ref(model + SHAPE_TABLE);
    if (rd32(model + SHAPE_COUNT) != LUIGI_SHAPE_COUNT || rd32(model + MESH_COUNT) != LUIGI_SHAPE_COUNT ||
        !in_heap(meshes) || !in_heap(shapes)) return 0;
    u32 eye_mesh = cgfx_ref(meshes + 4 * LUIGI_EYE_SHAPE);
    if (!in_heap(eye_mesh) || rd32(eye_mesh + MESH_SHAPE) != LUIGI_EYE_SHAPE ||
        rd32(eye_mesh + MESH_MATERIAL) != LUIGI_EYE || cgfx_ref(eye_mesh + MESH_OWNER) != model) return 0;
    u32 eye_shape = cgfx_ref(shapes + 4 * LUIGI_EYE_SHAPE);
    if (!in_heap(eye_shape) || rd32(eye_shape + 4) != 0x4A424F53u ||
        rd32(eye_shape + SHAPE_STREAM_COUNT) != EYE_STREAM_COUNT) return 0;
    u32 streams = cgfx_ref(eye_shape + SHAPE_STREAM_TABLE);
    if (!in_heap(streams)) return 0;
    u32 stream = cgfx_ref(streams);
    if (!in_heap(stream) || rd32(stream) != 0x40000002u || rd32(stream + STREAM_STRIDE) != EYE_VERTEX_STRIDE) return 0;
    if (rd32(eye_shape + SHAPE_GROUP_COUNT) != 1) return 0;
    u32 group = cgfx_ref(cgfx_ref(eye_shape + SHAPE_GROUP_TABLE));
    u32 bones = in_heap(group) ? cgfx_ref(group + GROUP_BONES) : 0;
    if (!in_heap(bones) || rd32(group) != 2 || rd32(group + 8) != 2 ||
        rd32(bones + 4 * EYE_HEAD_PALETTE_INDEX) != EYE_HEAD_BONE) return 0;

    u32 ghost_meshes = cgfx_ref(ghost_model + MESH_TABLE);
    u32 ghost_shapes = cgfx_ref(ghost_model + SHAPE_TABLE);
    u32 ghost_eye = 0;
    if (!in_heap(ghost_meshes) || !in_heap(ghost_shapes) ||
        rd32(ghost_model + MESH_COUNT) > 8 || rd32(ghost_model + SHAPE_COUNT) > 8) return 0;
    for (u32 i = 0; i < rd32(ghost_model + MESH_COUNT); i++) {
        u32 mesh = cgfx_ref(ghost_meshes + 4 * i);
        if (!in_heap(mesh) || rd32(mesh + MESH_MATERIAL) != GHOST_EYE) continue;
        u32 shape = rd32(mesh + MESH_SHAPE);
        if (shape >= rd32(ghost_model + SHAPE_COUNT)) return 0;
        ghost_eye = cgfx_ref(ghost_shapes + 4 * shape);
        break;
    }
    if (!in_heap(ghost_eye) || rd32(ghost_eye + SHAPE_GROUP_COUNT) != 1 ||
        rd32(ghost_eye + SHAPE_STREAM_COUNT) == 0) return 0;
    u32 ghost_group = cgfx_ref(cgfx_ref(ghost_eye + SHAPE_GROUP_TABLE));
    u32 ghost_stream = cgfx_ref(cgfx_ref(ghost_eye + SHAPE_STREAM_TABLE));
    if (!in_heap(ghost_group) || !in_heap(ghost_stream) || rd32(ghost_stream) != 0x40000002u ||
        rd32(ghost_stream + STREAM_STRIDE) != GHOST_VERTEX_STRIDE) return 0;
    u32 ghost_vertices = cgfx_ref(ghost_stream + STREAM_DATA);
    u32 ghost_bytes = rd32(ghost_stream + STREAM_DATA_SIZE);
    u32 ghost_faces = cgfx_ref(ghost_group + GROUP_FACE_TABLE);
    if (!in_heap(ghost_vertices) || !ghost_bytes || ghost_bytes > 18 * GHOST_VERTEX_STRIDE ||
        ghost_bytes % GHOST_VERTEX_STRIDE || !in_heap(ghost_faces) ||
        rd32(ghost_group + GROUP_FACE_COUNT) != 1) return 0;
    u32 face = cgfx_ref(ghost_faces);
    u32 face_indices = in_heap(face) ? cgfx_ref(face + FACE_INDEX_TABLE) : 0;
    u32 index_stream = in_heap(face_indices) ? cgfx_ref(face_indices) : 0;
    u32 indices = in_heap(index_stream) ? cgfx_ref(index_stream + INDEX_DATA) : 0;
    if (!in_heap(indices) || rd32(face) != 1) return 0;
    u32 index_bytes = rd32(index_stream + INDEX_DATA_SIZE);
    u32 native_vertices = rd32(stream + STREAM_GPU_ADDRESS);
    u32 native_indices = rd32(index_stream + INDEX_GPU_ADDRESS);
    if (!index_bytes || index_bytes > 128 || native_vertices < 0x1f000000u || native_vertices >= 0x1f600000u ||
        native_indices < 0x1f000000u || native_indices >= 0x1f600000u) return 0;
    u32 vertex_count = ghost_bytes / GHOST_VERTEX_STRIDE;
    u32 vertex_bytes = vertex_count * EYE_VERTEX_STRIDE;

    const u32 dict_size = DICT_ROOT_SIZE + LUIGI_MATERIAL_COUNT * DICT_ENTRY_SIZE;
    const u32 shape_table_size = LUIGI_SHAPE_COUNT * sizeof(u32);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = CMDL_HEADER_SIZE + dict_size + 2 * shape_table_size + MESH_SIZE + SHAPE_HEADER_SIZE +
                 sizeof(u32) + GROUP_SIZE + vertex_bytes + index_bytes + sizeof clone_group + 2 * 0x1f;
    F_002932A8(&guest);
    u32 copy = guest.r[0];
    if (!in_heap(copy)) return 0;
    u32 copy_dict = copy + CMDL_HEADER_SIZE;
    u32 copy_meshes = copy_dict + dict_size;
    u32 copy_mesh = copy_meshes + shape_table_size;
    u32 copy_shapes = copy_mesh + MESH_SIZE;
    u32 copy_eye = copy_shapes + shape_table_size;
    u32 copy_groups = copy_eye + SHAPE_HEADER_SIZE;
    u32 copy_group = copy_groups + sizeof(u32);
    u32 copy_vertices = (copy_group + GROUP_SIZE + 0x1f) & ~0x1fu;
    u32 copy_indices = (copy_vertices + vertex_bytes + 0x1f) & ~0x1fu;
    memcpy(g_mem + copy, g_mem + model, CMDL_HEADER_SIZE);
    memcpy(g_mem + copy_dict, g_mem + dict, dict_size);
    static const u8 offsets[] = {0x0c, 0x14, 0x2c, 0xd0, 0xe0};
    for (unsigned i = 0; i < sizeof offsets; i++) {
        u32 relative = rd32(model + offsets[i]);
        if (relative) wr32(copy + offsets[i], relative + model - copy);
    }
    cgfx_set_ref(copy + MATERIAL_DICTIONARY, copy_dict);
    cgfx_set_ref(copy + MESH_TABLE, copy_meshes);
    cgfx_set_ref(copy + SHAPE_TABLE, copy_shapes);
    memcpy(g_mem + copy_mesh, g_mem + eye_mesh, MESH_SIZE);
    static const u8 mesh_offsets[] = {0x0c, 0x14, 0x70};
    for (unsigned i = 0; i < sizeof mesh_offsets; i++)
        cgfx_set_ref(copy_mesh + mesh_offsets[i], cgfx_ref(eye_mesh + mesh_offsets[i]));
    // The mesh resolves its shape through its owner, which must be this copy.
    cgfx_set_ref(copy_mesh + MESH_OWNER, copy);
    memcpy(g_mem + copy_eye, g_mem + eye_shape, SHAPE_HEADER_SIZE);
    static const u8 eye_offsets[] = {0x0c, 0x14, 0x1c, SHAPE_STREAM_TABLE, 0x40};
    for (unsigned i = 0; i < sizeof eye_offsets; i++)
        cgfx_set_ref(copy_eye + eye_offsets[i], cgfx_ref(eye_shape + eye_offsets[i]));
    cgfx_set_ref(copy_eye + SHAPE_GROUP_TABLE, copy_groups);
    cgfx_set_ref(copy_groups, copy_group);
    memcpy(g_mem + copy_group, g_mem + group, GROUP_SIZE);
    cgfx_set_ref(copy_group + GROUP_BONES, bones);
    cgfx_set_ref(copy_group + GROUP_FACE_TABLE, ghost_faces);
    memcpy(g_mem + copy_indices, g_mem + indices, index_bytes);
    // Convert the ghost's rigid eye vertices from head-local coordinates to
    // Small Luigi's bind pose and skin them to his head. Move them slightly
    // forward so they sit in front of the surrounding face mesh.
    for (u32 i = 0; i < vertex_count; i++) {
        float ghost_vertex[8];
        memcpy(ghost_vertex, g_mem + ghost_vertices + i * GHOST_VERTEX_STRIDE, sizeof ghost_vertex);
        float eye_x = copysignf(8.85f, ghost_vertex[2]);
        float vertex[] = {
            eye_x + 0.8f * (ghost_vertex[2] - eye_x),
            81.5f - 0.8f * (ghost_vertex[1] + 21.56f),
            ghost_vertex[0] + 0.5f,
            ghost_vertex[5], -ghost_vertex[4], ghost_vertex[3], ghost_vertex[6], ghost_vertex[7],
        };
        u32 dst = copy_vertices + i * EYE_VERTEX_STRIDE;
        memcpy(g_mem + dst, vertex, sizeof vertex);
        wr32(dst + EYE_COLOR_OFFSET, 0xffffffffu);
        wr32(dst + EYE_BONE_OFFSET, EYE_HEAD_PALETTE_INDEX);
    }
    for (unsigned i = 0; i < LUIGI_SHAPE_COUNT; i++) {
        u32 mesh = i == LUIGI_EYE_SHAPE ? copy_mesh : cgfx_ref(meshes + 4 * i);
        u32 shape = i == LUIGI_EYE_SHAPE ? copy_eye : cgfx_ref(shapes + 4 * i);
        cgfx_set_ref(copy_meshes + 4 * i, mesh);
        cgfx_set_ref(copy_shapes + 4 * i, shape);
    }
    for (unsigned i = 0; i < LUIGI_MATERIAL_COUNT; i++) {
        u32 node = copy_dict + DICT_ROOT_SIZE + i * DICT_ENTRY_SIZE;
        u32 name = node + 8;
        u32 value = node + DICT_ENTRY_VALUE;
        wr32(name, rd32(name) + dict - copy_dict);
        wr32(value, ghost_material[i == LUIGI_EYE ? GHOST_EYE : 0] - value);
    }
    *group_name = copy_indices + index_bytes;
    memcpy(g_mem + *group_name, clone_group, sizeof clone_group);
    // The native command lists combine Luigi's uploaded vertex stream and the
    // ghost's eye indices. This pair identifies only the clone's eye draw.
    cosmic_eye_draw.scene = msr_scene_changes;
    cosmic_eye_draw.source_vertices = native_vertices - 0x07000000u;
    cosmic_eye_draw.source_indices = native_indices - 0x07000000u;
    cosmic_eye_draw.vertices = copy_vertices + 0x0c000000u;
    cosmic_eye_draw.indices = copy_indices + 0x0c000000u;
    return copy;
}

void msr_coop_cosmic_model(Cpu* cpu, u32 ghost, u32 wrapper) {
    int slot = cosmic_index(ghost);
    if (slot < 0 || !(slot ^ p1_is_luigi) || !cosmic_luigi_model ||
        cosmic_luigi_scene != msr_scene_changes || !in_heap(wrapper)) return;
    u32 core = rd32(wrapper);
    if (!in_heap(core)) return;
    u32 group_name = COSMIC_LUIGI_MESH;
    u32 purple = cosmic_purple_model(cpu, cosmic_luigi_model, rd32(core + 0xc), &group_name);
    wr32(core + 0xc, purple ? purple : cosmic_luigi_model);
    // The active player and the two clones each keep their own material layout.
    wr32(wrapper + 4, group_name);
    if (trace_positions) msr_receipt("2P test: Cosmic Clone %08X uses Luigi's mesh %08X%s",
                                     ghost, cosmic_luigi_model, purple ? " with the native ghost materials" : "");
}

static u32 cosmic_owner(int slot) {
    return slot ? luigi : mario;
}

void msr_coop_cosmic_init(Cpu* cpu, u32 ghost, u32 placement) {
    if (!test_enabled() || cosmic.building || !in_heap(ghost) || rd32(ghost) != COSMIC_VT) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = COSMIC_RECORDER_SLOT;
    F_00276588(&guest);
    u32 first = guest.r[0];
    if (!in_heap(first) || rd32(first) != COSMIC_RECORDER_VT || rd32(first + 8) != ghost ||
        !in_heap(rd32(first + 4)) || rd32(first + 0xc) != COSMIC_DELAY) return;

    guest.r[0] = COSMIC_RECORDER_SIZE;
    guest.r[14] = 0;
    F_002932A8(&guest);
    u32 second = guest.r[0];
    if (!in_heap(second)) return;
    memset(g_mem + second, 0, COSMIC_RECORDER_SIZE);
    wr32(second, COSMIC_RECORDER_VT);
    wr8(second + 0x1d, 1);
    guest.r[0] = second;
    guest.r[1] = COSMIC_DELAY;
    guest.r[14] = 0;
    F_0018D398(&guest);
    if (!in_heap(rd32(second + 4))) return;

    guest.r[0] = rd32(ghost + 0x10);
    guest.r[14] = 0;
    F_00396434(&guest);
    u32 partner = guest.r[0];
    // The constructor registers its last actor in the singleton. Keep vanilla
    // scene scripts addressed to the original GhostPlayer.
    wr32(first + 8, ghost);
    if (!in_heap(partner) || rd32(partner) != COSMIC_VT) return;
    wr32(second + 8, partner);
    memset(&cosmic, 0, sizeof cosmic);
    cosmic.scene = msr_scene_changes;
    cosmic.ghost[0] = ghost;
    cosmic.ghost[1] = partner;
    cosmic.history[0] = first;
    cosmic.history[1] = second;
    cosmic.building = 1;
    guest.r[0] = partner;
    guest.r[1] = placement;
    guest.r[14] = 0;
    F_0012C6EC(&guest);
    cosmic.building = 0;
    msr_receipt("2P: Cosmic Clones %08X and %08X have independent histories %08X and %08X",
                ghost, partner, first, second);
}

static void cosmic_reset_history(u32 history) {
    wr32(history + 0x10, 0);
    wr32(history + 0x14, 0);
    wr8(history + 0x1c, 1);
    wr8(history + 0x1d, 1);
}

int msr_coop_cosmic_record(Cpu* cpu, u32 history) {
    if (history != cosmic.history[0] || cosmic.scene != msr_scene_changes ||
        !cosmic.history[1] || !msr_coop_has_players()) return 0;
    u32 partner = cosmic.history[1];
    // Respect the scene's own pause/intro gate for both histories.
    wr32(partner + 0x18, rd32(history + 0x18));
    if (player_alive(cpu, luigi) && !cosmic.suspended[1]) {
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        guest.r[14] = 0;
        guest.r[0] = partner;
        cosmic.recording_cpu = &guest;
        cosmic.recording_owner = luigi;
        F_0018D638(&guest);
        cosmic.recording_cpu = NULL;
        cosmic.recording_owner = 0;
    }
    return cosmic.suspended[0] || !player_alive(cpu, mario);
}

u32 msr_coop_cosmic_history(u32 ghost, u32 history) {
    return cosmic_index(ghost) == 1 ? cosmic.history[1] : history;
}

u32 msr_coop_cosmic_position(u32 ghost, u32 position) {
    int slot = cosmic_index(ghost);
    if (slot < 0 || !msr_coop_has_players()) return position;
    u32 pose = rd32(cosmic_owner(slot) + 0x14);
    return in_heap(pose) ? pose + 4 : position;
}

int msr_coop_cosmic_update(Cpu* cpu, u32 ghost) {
    int slot = cosmic_index(ghost);
    if (slot < 0 || !msr_coop_has_players()) return 0;
    u32 owner = cosmic_owner(slot);
    if (player_alive(cpu, owner)) {
        if (cosmic.suspended[slot]) {
            cosmic.suspended[slot] = 0;
            if (trace_positions) msr_receipt("2P test: %s's Cosmic Clone starts recording again at %.2fs",
                                             player_name(owner), sched_now_ns() / 1e9);
        }
        return 0;
    }
    if (cosmic.suspended[slot]) return 1;
    cosmic.suspended[slot] = 1;
    cosmic_reset_history(cosmic.history[slot]);

    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = ghost;
    guest.r[1] = COSMIC_HIDE_ACTION;
    F_0027F23C(&guest);
    if (!rd8(ghost + COSMIC_IS_HIDDEN)) {
        guest.r[0] = ghost;
        guest.r[14] = 0;
        F_0027AE7C(&guest);
    }
    guest.r[0] = ghost;
    guest.r[1] = COSMIC_IDLE_STATE;
    guest.r[14] = 0;
    F_00280608(&guest);
    wr8(ghost + COSMIC_INVULNERABLE, 1);
    wr8(ghost + 0x67, 0); // no replay until a fresh history is ready
    if (trace_positions) msr_receipt("2P test: %s's Cosmic Clone vanished at %.2fs",
                                     player_name(owner), sched_now_ns() / 1e9);
    return 1;
}

int msr_coop_cosmic_reject(u32 ghost, u32 target) {
    int slot = cosmic_index(ghost);
    if (slot < 0 || !msr_coop_has_players()) return 0;
    u32 actor = tree_contact_player(target);
    return cosmic.suspended[slot] || (actor && actor != cosmic_owner(slot));
}

u32 msr_coop_player_one(Cpu* cpu, u32 player, u32 sp) {
    if (!test_enabled()) return player;
    if (cosmic.recording_cpu == cpu && cosmic.recording_owner) return cosmic.recording_owner;
    if (item_collector && msr_coop_has_players()) return item_collector;
    u32 caller = rd32(sp + 4);
    if (reserve_recipient && cpu == reserve_drop_cpu) {
        switch (caller) {
        case 0x2592FC: case 0x255C34: case 0x2D18F0: case 0x2D18FC: case 0x2D191C:
            return reserve_recipient;
        }
    }
    if (caller == P1_POSITION_RETURN) caller = rd32(sp + 12) | 1;   // odd: who asked for the position
    if (actor_target_cpu == cpu && actor_target && ((caller & 1u) || caller == 0x272A9Cu || caller == 0x272AB8u)) {
        if (trace_positions && (targeting_npc || actor_target == luigi)) {
            static unsigned last[3];
            unsigned now = (unsigned)(sched_now_ns() / 1000000000ull);
            if (now != last[targeting_npc]) {
                last[targeting_npc] = now;
                const char* subject = targeting_npc == 1 ? "a Toad" : targeting_npc == 2 ? "an NPC" : "an enemy";
                msr_receipt("2P test: %s targets %s at %us (read %08X)", subject, player_name(actor_target), now, caller);
            }
        }
        return actor_target;
    }
    u32 finisher = goal_rider();
    if (finisher && (camera_read(caller) || caller == 0x34D5DDu)) return finisher;
    if (telescope_has_camera(sched_now_ns()) && camera_read(caller) && msr_coop_has_players())
        return telescope.viewer;
    if (all_down()) {
        if (last_death_player) return last_death_player;
        // Native code can ask for the miss subject before deaths_frame records the second death.
        if (down[0] != down[1]) return down[0] ? luigi : mario;
    }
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
    run_moves(cpu);
    portal_frame(cpu);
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

// The native telescope binds the viewer. Temporarily remove the other living
// player from updates and contacts, then return them without changing lives or form.
int msr_coop_telescope_reject(u32 scope, u32 message, u32 sender) {
    if (telescope.course != COURSE_ID || !telescope.scope ||
        (message != TELESCOPE_BIND && message != TELESCOPE_RELEASE)) return 0;
    u32 actor = tree_contact_player(sender);
    return actor && (scope != telescope.scope || actor != telescope.viewer);
}

static void clear_player_velocity(Cpu* cpu, u32 actor) {
    void F_0027A1D0(Cpu*);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = actor;
    guest.r[1] = GUEST_ZERO_VECTOR;
    guest.r[14] = 0;
    F_0027A1D0(&guest);
}

void msr_coop_telescope_bind(Cpu* cpu, u32 scope, u32 controller) {
    if (!msr_coop_has_players() || !in_heap(controller) ||
        (telescope.course == COURSE_ID && telescope.scope)) return;
    u32 viewer = controller == rd32(mario + PLAYER_CLIMB_CONTROLLER) ? mario : luigi;
    if (controller != rd32(viewer + PLAYER_CLIMB_CONTROLLER)) return;
    telescope.course = COURSE_ID;
    telescope.scope = scope;
    telescope.viewer = viewer;
    telescope.parked = 0;
    telescope.camera_return_until = 0;
    telescope.revive_pressed = 0;
    atomic_store_explicit(&telescope_second_controller, viewer == luigi, memory_order_relaxed);
    camera_leader = viewer;

    u32 partner = other_player(viewer);
    if (player_alive(cpu, partner)) {
        if (rd32(partner + PLAYER_BOUND_SENSOR)) {
            Cpu guest = *cpu;
            guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
            guest.r[0] = partner;
            guest.r[14] = 0;
            msr_call_indirect(&guest, rd32(PLAYER_VTABLE + 0x6c));
        }
        telescope.parked = partner;
        clear_player_velocity(cpu, partner);
        revive_visibility(cpu, partner, 0);
        player_contact_enabled(cpu, partner, 0);
    }
    if (trace_positions) msr_receipt("2P test: %s takes the binoculars (parked %s) at %.2fs",
                                     player_name(viewer), telescope.parked ? player_name(partner) : "none",
                                     sched_now_ns() / 1e9);
}

int msr_coop_telescope_update(Cpu* cpu, u32 nerve) {
    if (telescope_input_cpu == cpu || telescope.course != COURSE_ID ||
        !telescope.scope || rd32(nerve) != telescope.scope) return 0;
    // Update downed-player input even on frames when the telescope owns the camera.
    Cpu* previous = telescope_input_cpu;
    deaths_frame(cpu);
    if (telescope.viewer != luigi) return 0;
    telescope_input_cpu = cpu;
    msr_call_indirect(cpu, 0x34F8C4u);
    telescope_input_cpu = previous;
    return 1;
}

u32 msr_coop_telescope_stick(Cpu* cpu, u32 stick, u32 scratch) {
    if (cpu != telescope_input_cpu) return stick;
    const float axes[2] = {msr_luigi_circle_x / 156.0f, msr_luigi_circle_y / 156.0f};
    memcpy(g_mem + scratch, axes, sizeof axes);
    return scratch;
}

void msr_coop_telescope_place_partner(Cpu* cpu, u32 scope, u32 exit_pos) {
    if (telescope.course != COURSE_ID || scope != telescope.scope || !telescope.parked) return;
    // Use the native exit placement as it is applied to the viewer.
    float position[3], base[3];
    memcpy(position, g_mem + exit_pos, sizeof position);
    if (player_position(scope, base)) {
        float x = position[0] - base[0], z = position[2] - base[2];
        float distance = hypotf(x, z);
        if (distance > 1.0f) {
            position[0] += 55.0f * z / distance;
            position[2] -= 55.0f * x / distance;
        }
    }
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    place_bound_player(&guest, rd32(telescope.parked + PLAYER_CLIMB_CONTROLLER), position);
}

void msr_coop_telescope_release(Cpu* cpu, u32 scope) {
    if (telescope.course != COURSE_ID || scope != telescope.scope) return;
    u32 partner = telescope.parked;
    telescope.scope = telescope.parked = 0;
    atomic_store_explicit(&telescope_second_controller, 0, memory_order_relaxed);
    telescope.camera_return_until = sched_now_ns() + TELESCOPE_CAMERA_RETURN_NS;
    if (partner) {
        clear_player_velocity(cpu, partner);
        u32 wait = player_wait_state(partner);
        if (wait) set_player_state(partner, wait + 0xc);
        revive_visibility(cpu, partner, 1);
        player_contact_enabled(cpu, partner, 1);
    }
    if (trace_positions)
        msr_receipt("2P test: %s releases the binoculars at %.2fs (restored %s)",
                    player_name(telescope.viewer), sched_now_ns() / 1e9, partner ? player_name(partner) : "none");
}

// CoinRedStarter uses one native completion and sound for the whole group. Its form
// checks normally read player one. Check the living players before deciding the reward.
u32 msr_coop_red_ring_reward(u32 original, int one_up) {
    if (!msr_coop_has_players()) return original;
    const u32 players[] = {mario, luigi};
    for (int i = 0; i < 2; ++i) {
        if (!player_alive(NULL, players[i])) continue;
        u32 form = player_form_holder(players[i]);
        if (!in_heap(form)) continue;
        u32 kind = rd32(form);
        if (one_up ? kind >= 2 && kind <= 6 : kind <= 1) return 1;
    }
    return 0;
}

int msr_coop_red_ring_spawn(Cpu* cpu, u32 ring, u32 direction, u32 birth) {
    if (!msr_coop_has_players()) return 0;
    const u32 players[] = {mario, luigi};
    float pos[2][3];
    int ready[2];
    for (int i = 0; i < 2; ++i)
        ready[i] = player_alive(NULL, players[i]) && player_position(players[i], pos[i]);
    int split = ready[0] && ready[1] &&
                fabsf(pos[0][0] - pos[1][0]) < SPLIT_SIDE &&
                fabsf(pos[0][2] - pos[1][2]) < SPLIT_SIDE;
    for (int i = 0; i < 2; ++i) {
        if (!ready[i]) continue;
        if (split) {
            float side = i ? SPLIT_SIDE * 0.5f : -SPLIT_SIDE * 0.5f;
            pos[i][0] -= view_z * side;
            pos[i][2] += view_x * side;
        }
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        guest.r[14] = 0;
        guest.r[0] = ring;
        guest.r[1] = guest.r[13];
        guest.r[2] = direction;
        memcpy(g_mem + guest.r[1], pos[i], sizeof pos[i]);
        appeared_powerup = 0;
        msr_call_indirect(&guest, birth);
        if (trace_positions && appeared_powerup)
            msr_receipt("2P test: red coin ring spawned reward %08X for %s",
                        appeared_powerup, player_name(players[i]));
    }
    return ready[0] || ready[1];
}

void msr_coop_red_ring_activated(u32 sender, u32 ring) {
    u32 actor = trace_positions ? tree_contact_player(sender) : 0;
    if (actor)
        msr_receipt("2P test: %s activated red coin ring %08X at %.2fs",
                    player_name(actor), ring, sched_now_ns() / 1e9);
}

u32 msr_coop_trample_subject(u32 selected, u32 sender) {
    u32 actor = tree_contact_player(sender);
    return actor && player_alive(NULL, actor) ? actor : selected;
}

void msr_coop_trample_activated(u32 sender) {
    u32 actor = trace_positions ? tree_contact_player(sender) : 0;
    if (actor) msr_receipt("2P test: %s pressed a P-switch at %.2fs", player_name(actor), sched_now_ns() / 1e9);
}

u32 msr_coop_note_reward_subject(u32 selected, u32 sender) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return selected;
    if (trace_positions)
        msr_receipt("2P test: %s collected the final note and gets the reward at %.2fs",
                    player_name(actor), sched_now_ns() / 1e9);
    return actor;
}

enum { SEESAW_VT = 0x3C98FC, SEESAW_TARGET = 0x98, SEESAW_RIDERS = 0xB8,
       SEESAW_DUAL_RIDERS = 0xB9, SEESAW_RIDER_TARGETS = 0xBC };

void msr_coop_seesaw_contact(u32 seesaw, u32 sender, u32 target) {
    u32 actor = tree_contact_player(sender);
    if (!actor || rd32(seesaw) != SEESAW_VT || !player_alive(NULL, actor)) return;
    unsigned slot = actor == luigi;
    memcpy(g_mem + seesaw + SEESAW_RIDER_TARGETS + slot * 12, g_mem + target, 12);
    wr8(seesaw + SEESAW_RIDERS, rd8(seesaw + SEESAW_RIDERS) | (1u << slot));
}

void msr_coop_seesaw_weight(u32 seesaw) {
    if (!msr_coop_has_players() || rd32(seesaw) != SEESAW_VT) return;
    int both = rd8(seesaw + SEESAW_RIDERS) == 3;
    wr8(seesaw + SEESAW_RIDERS, 0);
    if (both) {
        // The game has already clamped each contact to the seesaw's tilt range.
        // Use the center of both riders' loads and keep the native damping.
        float targets[2][3], center[3];
        memcpy(targets, g_mem + seesaw + SEESAW_RIDER_TARGETS, sizeof targets);
        for (int i = 0; i < 3; ++i) center[i] = (targets[0][i] + targets[1][i]) * 0.5f;
        memcpy(g_mem + seesaw + SEESAW_TARGET, center, sizeof center);
    }
    if (trace_positions && both != rd8(seesaw + SEESAW_DUAL_RIDERS))
        msr_receipt("2P test: seesaw combined load %s at %.2fs", both ? "engaged" : "released", sched_now_ns() / 1e9);
    wr8(seesaw + SEESAW_DUAL_RIDERS, both);
}

// BalanceTruck has a single signed weight input at +0x90. Keep a short native-style
// contact timeout for each player so the last collision message cannot decide for both.
enum { TRUCK_VT = 0x3C6BDC, TRUCK_CONTACTS = 0xB4, TRUCK_CONFLICT = 0xB6, TRUCK_DUAL_LIGHTS = 0xB7,
       TRUCK_DUAL_CLIP = 0xB8, TRUCK_DRIVE = 0x88, TRUCK_SIDE = 0x90, TRUCK_SPEED = 0x9C,
       TRUCK_FRONT = 0x26D8B4, TRUCK_BACK = 0x26D8C0, TRUCK_WAIT = 0x26D8C8,
       CANM_DICTIONARY = 0x28, CANM_TREE_SIZE = 0x3C, CGFX_ENTRY_SIZE = 0x10 };

int msr_coop_truck_press(u32 truck, u32 sender, float distance) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return 0;
    u32 contact = truck + TRUCK_CONTACTS + (actor == luigi);
    s8 held = (s8)g_mem[contact];
    if (distance > 25.0f || (distance >= -25.0f && held > 0)) wr8(contact, 3);
    else if (distance < -25.0f || held < 0) wr8(contact, (u8)-3);
    return 1;
}

void msr_coop_truck_weight(u32 truck) {
    if (!msr_coop_has_players() || rd32(truck) != TRUCK_VT) return;
    int forward = 0, backward = 0;
    for (unsigned i = 0; i < 2; ++i) {
        u32 contact = truck + TRUCK_CONTACTS + i;
        s8 held = (s8)g_mem[contact];
        forward |= held > 0;
        backward |= held < 0;
        wr8(contact, held - (held > 0) + (held < 0));
    }
    wr32(truck + TRUCK_SIDE, (u32)(forward - backward));
    int opposed = forward && backward;
    if (trace_positions && opposed != g_mem[truck + TRUCK_CONFLICT])
        msr_receipt("2P test: opposite balance platform inputs %s at %.2fs",
                    opposed ? "engaged" : "released", sched_now_ns() / 1e9);
    wr8(truck + TRUCK_CONFLICT, opposed);
    if (!opposed) return;
    wr32(truck + TRUCK_DRIVE, 0);
    float speed;
    memcpy(&speed, g_mem + truck + TRUCK_SPEED, sizeof speed);
    speed = fabsf(speed) < 0.15f ? 0.0f : speed * 0.8f;
    memcpy(g_mem + truck + TRUCK_SPEED, &speed, sizeof speed);
}

static u32 truck_find_material_action(Cpu* guest, u32 actions, u32 name) {
    guest->r[0] = actions;
    guest->r[1] = name;
    guest->r[14] = 0;
    msr_call_indirect(guest, 0x24E5D8u);
    return guest->r[0];
}

static int truck_make_dual_clip(u32 clip, u32 front, u32 back) {
    if (!in_heap(front) || !in_heap(back)) return 0;
    if (rd32(front) != 0x4D4E4143u || rd32(back) != 0x4D4E4143u ||
        rd32(front + 0x1C) != 0xC || rd32(back + 0x1C) != 0xC) return 0;
    u32 front_tree = front + CANM_DICTIONARY, back_tree = back + CANM_DICTIONARY;
    if (rd32(front_tree) != 0x54434944u || rd32(back_tree) != 0x54434944u ||
        rd32(front_tree + 4) != CANM_TREE_SIZE || rd32(back_tree + 4) != CANM_TREE_SIZE ||
        rd32(front_tree + 8) != 2u || rd32(back_tree + 8) != 2u) return 0;
    memcpy(g_mem + clip, g_mem + front, CANM_DICTIONARY + CANM_TREE_SIZE);
    // Front animates Constant0 on, Back animates Constant1 on. The new dictionary
    // keeps both lit curves. Each relative link is based on the address of its field.
    const unsigned links[] = {8, 12, CANM_DICTIONARY + 0x24u, CANM_DICTIONARY + 0x28u,
                              CANM_DICTIONARY + 0x24u + CGFX_ENTRY_SIZE,
                              CANM_DICTIONARY + 0x28u + CGFX_ENTRY_SIZE};
    for (unsigned i = 0; i < sizeof links / sizeof links[0]; ++i) {
        unsigned offset = links[i];
        u32 source = (i == 5 ? back : front) + offset;
        wr32(clip + offset, source + rd32(source) - (clip + offset));
    }
    return 1;
}

void msr_coop_truck_lights(Cpu* cpu, u32 truck) {
    if (!msr_coop_has_players() || rd32(truck) != TRUCK_VT) return;
    int opposed = g_mem[truck + TRUCK_CONFLICT];
    if (opposed == g_mem[truck + TRUCK_DUAL_LIGHTS]) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    u32 action = TRUCK_FRONT, front_entry = 0, front_clip = 0;
    if (opposed) {
        u32 material = rd32(rd32(rd32(truck + 0x28)) + 0x28u);
        if (!in_heap(material)) return;
        u32 table = rd32(material + 4);
        if (!in_heap(table)) return;
        front_entry = truck_find_material_action(&guest, table, TRUCK_FRONT);
        u32 back_entry = truck_find_material_action(&guest, table, TRUCK_BACK);
        if (!in_heap(front_entry) || !in_heap(back_entry)) return;
        front_clip = rd32(front_entry + 4);
        if (!truck_make_dual_clip(truck + TRUCK_DUAL_CLIP, front_clip, rd32(back_entry + 4))) return;
        wr32(front_entry + 4, truck + TRUCK_DUAL_CLIP);
    } else {
        s32 side = (s32)rd32(truck + TRUCK_SIDE);
        action = side > 0 ? TRUCK_FRONT : side < 0 ? TRUCK_BACK : TRUCK_WAIT;
    }
    guest.r[0] = truck;
    guest.r[1] = action;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x2687FCu);  // material animation only
    if (front_entry) wr32(front_entry + 4, front_clip);
    if (guest.r[0]) {
        wr8(truck + TRUCK_DUAL_LIGHTS, opposed);
        if (opposed && trace_positions) msr_receipt("2P test: both balance platform lights at %.2fs", sched_now_ns() / 1e9);
    }
}

u32 msr_coop_brick_is_small(u32 original, u32 sender) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return original;
    u32 form = player_form_holder(actor);
    if (!in_heap(form)) return original;
    u32 small = rd32(form) == 1;
    if (trace_positions)
        msr_receipt("2P test: %s hits a brick in form %u (%s)", player_name(actor),
                    rd32(form), small ? "bump" : "break");
    return small;
}

// 0x316780 receives the goal's bind messages. Hold each sender's controller at the pole while
// waiting for the second grab, then run the goal actor's one course-clear sequence. Repeat its
// rider-only pose and animation calls for the second controller while the stage clears once.
enum { GOAL_RIDER = 0x68, GOAL_VELOCITY = 0x84, GOAL_CAUGHT = 0xB8, GOAL_SENDER = 0xF0,
       GOAL_START_STATE = 0x3F16AC, GOAL_HOLD_ACTION = 0x3B7260, GOAL_JUMP_PLACEMENT_RETURN = 0x317620,
       GOAL_FLAG_ACTOR = 0xC8, GOAL_TYPE = 0x64, GOAL_TYPE_LAST = 2,
       GOAL_TOP_PLACEMENT_RETURN = 0x317194, GOAL_TOP_ACTION = 0x317308,
       GOAL_SLIDE_ACTION_RETURN = 0x3169F4,
       GOAL_JUMP_ACTION = 0x317664, GOAL_LAST_JUMP_RETURN = 0x3173E8,
       GOAL_LAND_ACTION = 0x317684, GOAL_LAST_LAND_RETURN = 0x317614,
       GOAL_POSE_ACTION = 0x3B72C4, GOAL_LAST_POSE_RETURN = 0x3177E4, GAME_STRING_VT = 0x3D9C3C };
#define COOP_GRACE_NS 5000000000ull
#define LAST_GOAL_JUMP_DELAY_NS 10000000000ull
#define GOAL_HEIGHT_TIE_EPSILON 0.05f
enum { GOAL_NO_TOP, GOAL_AT_TOP, GOAL_SLIDING_FROM_TOP };
typedef struct {
    u64 due;
    u32 fn, arg[4];
} GoalRiderCall;
static struct {
    unsigned course, ending_scene;
    u32 ending_course;
    u32 pole, first, first_sensor, first_controller, second_controller;
    u32 flag_winner;
    u64 deadline;
    int started, jumping, ending_names_luigi, top_phase;
    float base[3], hold[3], velocity[3], flag_height, height_offset, top_height, screen_right[2], side[2];
    // The native jump and landing are fewer than 60 updates, with up to two
    // transforms per update. Keep the guest stack arguments by value.
    GoalRiderCall dismount[192];
    unsigned recorded, replayed;
} goal;
void F_002786A4(Cpu* c);
void F_0027303C(Cpu* c);
void F_00280654(Cpu* c);
void F_00278614(Cpu* c);

static int goal_in_progress(void) {
    return goal.pole && goal.course == COURSE_ID && msr_coop_has_players();
}

static u32 goal_rider(void) {
    return goal.started && goal_in_progress() ? goal.first : 0;
}

static int player_parked(u32 actor) {
    if (actor != mario && actor != luigi) return 0;
    if (telescope_parked(actor)) return 1;
    return !goal.second_controller && goal_rider() && actor != goal.first;
}

int msr_coop_final_test_ending(u32 course, u32 caller) {
    if (final_world != WORLD_8_FINAL_COURSE_LIST || !course) return 0;
    switch (caller) {
    case 0x183428:  // Course clear chooses its next scene.
        if (!goal_rider() || goal.ending_scene != msr_scene_changes) return 0;
        // The launcher loads the final castle through World 1-1.
        goal.ending_course = course;
        msr_receipt("2P test: World 8 flagpole clear starts the native ending");
        return 1;
    case 0x18B178:  // Ending initialization chooses the credits or the letter.
        return course == goal.ending_course;
    case 0x3692F0:  // Save the ending after the credits finish.
        if (course != goal.ending_course) return 0;
        goal.ending_course = 0;
        return 1;
    default:
        return 0;
    }
}

static int actor_is_luigi(u32 actor) {
    return (actor == luigi) != p1_is_luigi;
}

static int peach_names_luigi(Cpu* cpu) {
    u32 luigi_actor = p1_is_luigi ? mario : luigi;
    return player_alive(cpu, luigi_actor) && !player_alive(cpu, other_player(luigi_actor));
}

u32 msr_coop_peach_voice(Cpu* cpu, u32 sound) {
    enum {
        PEACH_SAVED_MARIO = 0x01000762u, PEACH_SAVED_LUIGI = 0x01000763u,
        PEACH_ENDING_MARIO = 0x01000764u, PEACH_ENDING_LUIGI = 0x01000765u,
    };
    if (sound < PEACH_SAVED_MARIO || sound > PEACH_ENDING_LUIGI) return sound;
    int names_luigi;
    if (msr_coop_has_players()) {
        names_luigi = peach_names_luigi(cpu);
    } else if (sound >= PEACH_ENDING_MARIO && goal.ending_scene &&
               msr_scene_changes == goal.ending_scene + 1) {
        // The ending demo can start after the course has released both player actors.
        names_luigi = goal.ending_names_luigi;
    } else {
        return sound;
    }
    if (trace_positions) msr_receipt("2P test: Peach calls %s in %s at %.2fs",
        names_luigi ? "Luigi" : "Mario", sound < PEACH_ENDING_MARIO ? "the rescue" : "the ending",
        sched_now_ns() / 1e9);
    return (sound < PEACH_ENDING_MARIO ? PEACH_SAVED_MARIO : PEACH_ENDING_MARIO) +
           (u32)names_luigi;
}

u32 msr_coop_goal_flag_color(u32 game_luigi, u32 flag) {
    u32 winner = goal_rider() ? goal.flag_winner : 0;
    return winner && flag == rd32(goal.pole + GOAL_FLAG_ACTOR) ? (u32)actor_is_luigi(winner) : game_luigi;
}

float msr_coop_goal_flag_height(u32 pole, float height) {
    if (!goal_rider() || goal.pole != pole || goal.first == goal.flag_winner ||
        rd32(pole + GOAL_TYPE) != GOAL_TYPE_LAST) return height;
    return goal.flag_height;
}

static void goal_camera_frame(u32 cam) {
    if (!goal.second_controller || goal.jumping || cam < 0x08000000u || cam >= 0x18000000u - 0x60u) return;
    float eye[3], target[3];
    memcpy(eye, g_mem + cam + 0x34, sizeof eye);
    memcpy(target, g_mem + cam + 0x40, sizeof target);
    float dx = target[0] - eye[0], dz = target[2] - eye[2];
    float length = sqrtf(dx * dx + dz * dz);
    if (!(length > 1.0f)) return;
    goal.screen_right[0] = -dz / length;
    goal.screen_right[1] = dx / length;
}

int msr_coop_goal_reject(u32 pole, u32 message, u32 sender) {
    if (!goal_in_progress() || (message != 0x37 && message != 0x38)) return 0;
    u32 actor = tree_contact_player(sender);
    return pole != goal.pole || !actor || actor == goal.first || goal.second_controller ||
           goal.started || catch_up_time(sched_now_ns()) >= goal.deadline;
}

u32 msr_coop_goal_probe_position(u32 fallback, u32 pole) {
    if (!msr_coop_has_players()) return fallback;
    u32 actor;
    if (goal_in_progress() && pole == goal.pole) {
        actor = goal.started || goal.second_controller || !goal.deadline ? goal.first : other_player(goal.first);
    } else if (!player_alive(NULL, mario) || !player_alive(NULL, luigi)) {
        actor = player_alive(NULL, mario) ? mario : luigi;
    } else {
        float p[3], a[3], b[3];
        if (!player_position(pole, p) || !player_position(mario, a) || !player_position(luigi, b)) return fallback;
        float dx1 = a[0] - p[0], dz1 = a[2] - p[2], dx2 = b[0] - p[0], dz2 = b[2] - p[2];
        actor = dx2 * dx2 + dz2 * dz2 < dx1 * dx1 + dz1 * dz1 ? luigi : mario;
    }
    u32 pose = rd32(actor + 0x14);
    return in_heap(pose) ? pose + 4 : fallback;
}

static void place_bound_player(Cpu* cpu, u32 controller, const float pos[3]) {
    cpu->r[0] = controller;
    cpu->r[1] = cpu->r[13];
    memcpy(g_mem + cpu->r[1], pos, 3 * sizeof(float));
    cpu->r[14] = 0;
    F_002698A4(cpu);
}

static void play_goal_rider_call(Cpu* cpu, const GoalRiderCall* call) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = goal.second_controller;
    guest.r[1] = guest.r[13];
    guest.r[14] = 0;
    memcpy(g_mem + guest.r[1], call->arg, sizeof call->arg);
    msr_call_indirect(&guest, call->fn);
    if (trace_positions && call->fn == 0x273098u)
        msr_receipt("2P test: %s receives the native goal jump direction at %.2fs",
            player_name(other_player(goal.first)), sched_now_ns() / 1e9);
    if (trace_positions && call->fn == 0x27303Cu && goal.recorded)
        msr_receipt("2P test: %s plays %s at the final goal at %.2fs",
            player_name(other_player(goal.first)), (const char*)g_mem + call->arg[1], sched_now_ns() / 1e9);
}

int msr_coop_goal_touch(Cpu* cpu, u32 pole, u32 sender, u32 receiver) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return 0;
    if (!player_alive(cpu, actor)) return 0;
    if (msr_coop_goal_reject(pole, 0x38, sender)) return 1;
    float base[3], pos[3];
    if (!player_position(pole, base) || !player_position(actor, pos)) return 0;
    pos[0] = base[0];
    pos[1] = fmaxf(base[1] + 90.0f, fminf(base[1] + 660.0f, pos[1]));
    pos[2] = base[2];

    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = receiver;
    guest.r[1] = sender;
    guest.r[14] = 0;
    F_002786A4(&guest);
    u32 controller = guest.r[0];
    if (!in_heap(controller)) return 0;
    remove_propeller_box(cpu, actor, 1);
    if (trace_positions) msr_receipt("2P test: %s grabbed goal pole at %.2fs (height %.2f)",
                                     player_name(actor), sched_now_ns() / 1e9, pos[1] - base[1]);
    if (!goal_in_progress()) {
        memset(&goal, 0, sizeof goal);
        goal.course = COURSE_ID;
        goal.pole = pole;
        goal.first = actor;
        goal.first_sensor = sender;
        goal.first_controller = controller;
        goal.flag_winner = actor;
        goal.flag_height = pos[1];
        if (player_alive(cpu, other_player(actor))) goal.deadline = catch_up_time(sched_now_ns()) + COOP_GRACE_NS;
        memcpy(goal.base, base, sizeof base);
        memcpy(goal.hold, pos, sizeof pos);
    } else {
        float gap = pos[1] - goal.hold[1];
        int higher = gap > GOAL_HEIGHT_TIE_EPSILON;
        if (higher) {
            goal.flag_winner = actor;
            goal.flag_height = pos[1];
        }
        // Mario takes the rescue jump in a joint finale. Flag credit still follows the higher grab.
        int takes_lead = rd32(pole + GOAL_TYPE) == GOAL_TYPE_LAST ? !actor_is_luigi(actor) : higher;
        goal.second_controller = controller;
        if (takes_lead) {
            goal.second_controller = goal.first_controller;
            goal.first = actor;
            goal.first_sensor = sender;
            goal.first_controller = controller;
            memcpy(goal.hold, pos, sizeof pos);
            gap = -gap;
        }
        if (fabsf(gap) < 90.0f)
            gap = gap < 0.0f || goal.hold[1] >= base[1] + 570.0f ? -90.0f : 90.0f;
        goal.height_offset = gap;
        if (!takes_lead) pos[1] = goal.hold[1] + goal.height_offset;
    }
    if (actor == goal.first) {
        u32 data = rd32(actor + 0x74);
        u32 movement = in_heap(data) ? rd32(data) : 0;
        memset(goal.velocity, 0, sizeof goal.velocity);
        if (in_heap(movement)) memcpy(goal.velocity, g_mem + movement + 0x24, sizeof goal.velocity);
    }
    place_bound_player(&guest, controller, pos);
    guest.r[0] = controller;
    guest.r[1] = guest.r[13];
    guest.r[14] = 0;
    wr32(guest.r[1], GAME_STRING_VT);
    wr32(guest.r[1] + 4, GOAL_HOLD_ACTION);
    F_0027303C(&guest);
    return 1;
}

void msr_coop_goal_frame(Cpu* cpu, u32 pole) {
    if (!goal_in_progress() || goal.pole != pole) return;
    u64 now = sched_now_ns();
    if (goal.started) {
        while (goal.replayed < goal.recorded && goal.dismount[goal.replayed].due <= now)
            play_goal_rider_call(cpu, &goal.dismount[goal.replayed++]);
        return;
    }
    if (!goal.second_controller && catch_up_time(now) < goal.deadline && player_alive(cpu, other_player(goal.first))) return;
    goal.started = 1;
    u32 spectator = other_player(goal.first);
    if (!goal.second_controller && player_alive(cpu, spectator)) {
        remove_propeller_box(cpu, spectator, 1);
        player_contact_enabled(cpu, spectator, 0);
        if (trace_positions) msr_receipt("2P test: %s waits out the goal sequence at %.2fs",
                                         player_name(spectator), now / 1e9);
    }
    if (rd32(pole + GOAL_TYPE) == GOAL_TYPE_LAST) {
        goal.ending_scene = msr_scene_changes;
        goal.ending_names_luigi = peach_names_luigi(cpu);
    }
    wr32(pole + GOAL_RIDER, goal.first_controller);
    wr32(pole + GOAL_SENDER, goal.first_sensor);
    memcpy(g_mem + pole + GOAL_VELOCITY, goal.velocity, sizeof goal.velocity);
    g_mem[pole + GOAL_CAUGHT] = 1;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = pole;
    guest.r[14] = 0;
    F_00280654(&guest);
    guest.r[14] = 0;
    F_00278614(&guest);
    guest.r[0] = pole;
    guest.r[1] = GOAL_START_STATE;
    guest.r[14] = 0;
    F_00280608(&guest);
    if (trace_positions) msr_receipt("2P test: %s goal sequence at %.2fs (%s leads, %s's flag at height %.2f)",
                                     goal.second_controller ? "joint" : "solo", now / 1e9,
                                     player_name(goal.first), player_name(goal.flag_winner), goal.flag_height - goal.base[1]);
}

static void goal_top_positions(u32 native_position, float other[3]) {
    float lead[3];
    memcpy(lead, other, sizeof lead);
    int lead_at_top = goal.flag_winner == goal.first;
    float* lower = lead_at_top ? other : lead;
    // The pole supplies a single trajectory from its top. Keep the lower
    // rider at their own grab point, then apply only the downward travel.
    float lower_height = goal.hold[1] + (lead_at_top ? goal.height_offset : 0.0f);
    if (goal.top_phase == GOAL_AT_TOP) {
        lower[0] = goal.base[0];
        lower[2] = goal.base[2];
    } else {
        lower_height += fminf(0.0f, other[1] - goal.top_height);
    }
    lower[1] = fmaxf(goal.base[1] + 90.0f, lower_height);
    if (!lead_at_top) memcpy(g_mem + native_position, lead, sizeof lead);
}

u32 msr_coop_goal_top_controller(u32 pole, u32 native_controller) {
    if (goal_rider() && goal.pole == pole && goal.top_phase == GOAL_AT_TOP && goal.flag_winner != goal.first)
        return goal.second_controller;
    return native_controller;
}

void msr_coop_goal_mirror(Cpu* cpu, u32 controller, u32 arg, u32 caller, u32 fn) {
    if (!goal_rider() || !goal.second_controller || controller != goal.first_controller ||
        !((caller >= 0x3169F4u && caller <= 0x31806Cu) || (caller >= 0x34D608u && caller <= 0x34D6F0u))) return;
    GoalRiderCall call = {.fn = fn};
    int final_pole = rd32(goal.pole + GOAL_TYPE) == GOAL_TYPE_LAST;
    if (fn == 0x2698A4u) {
        if (caller == GOAL_JUMP_PLACEMENT_RETURN) goal.jumping = 1;
        float pos[3];
        memcpy(pos, g_mem + arg, sizeof pos);
        if (caller == GOAL_TOP_PLACEMENT_RETURN) {
            goal.top_phase = GOAL_AT_TOP;
            goal.top_height = pos[1];
        }
        if (goal.jumping) {
            float dx = pos[0] - goal.base[0], dz = pos[2] - goal.base[2];
            float distance = sqrtf(dx * dx + dz * dz);
            if (goal.side[0] == 0.0f && goal.side[1] == 0.0f && distance > 25.0f) {
                float direction = final_pole || actor_is_luigi(goal.first) ? -1.0f : 1.0f;
                if (goal.screen_right[0] != 0.0f || goal.screen_right[1] != 0.0f) {
                    goal.side[0] = direction * goal.screen_right[0];
                    goal.side[1] = direction * goal.screen_right[1];
                } else {
                    goal.side[0] = direction * dx / distance;
                    goal.side[1] = direction * dz / distance;
                }
            }
            float blend = fminf(distance / 145.0f, 1.0f);
            pos[0] += goal.side[0] * 150.0f * blend;
            pos[2] += goal.side[1] * 150.0f * blend;
            if (goal.top_phase == GOAL_NO_TOP) pos[1] += goal.height_offset * (1.0f - blend);
        } else if (goal.top_phase != GOAL_NO_TOP) {
            goal_top_positions(arg, pos);
        } else {
            pos[1] = fmaxf(goal.base[1] + 45.0f, fminf(goal.base[1] + 700.0f, pos[1] + goal.height_offset));
        }
        memcpy(call.arg, pos, sizeof pos);
    } else if (fn == 0x26AA80u || fn == 0x273098u) {
        // Match the lead rider's rotation. Only the position above is displaced.
        size_t size = fn == 0x26AA80u ? 4 * sizeof(float) : 3 * sizeof(float);
        memcpy(call.arg, g_mem + arg, size);
    } else {
        call.arg[0] = rd32(arg);
        call.arg[1] = rd32(arg + 4);
        if (fn == 0x27303Cu && call.arg[1] == GOAL_TOP_ACTION) {
            if (goal.flag_winner == goal.first) return;
            // The final pole still binds Mario as the rescue rider.
            // Send its top animation to Luigi when he earned the top grab.
            wr32(arg + 4, GOAL_HOLD_ACTION);
        }
        if (fn == 0x27303Cu && caller == GOAL_SLIDE_ACTION_RETURN && goal.top_phase == GOAL_AT_TOP)
            goal.top_phase = GOAL_SLIDING_FROM_TOP;
        if (final_pole && fn == 0x27303Cu) {
            if (caller == GOAL_LAST_LAND_RETURN) call.arg[1] = GOAL_LAND_ACTION;
            if (caller == GOAL_LAST_POSE_RETURN) call.arg[1] = GOAL_POSE_ACTION;
        }
    }

    // Let the lead start on time. Hold the other rider at the pole until the
    // recorded jump, trajectory, landing and regular pose are ready to play.
    int starts_dismount = fn == 0x27303Cu && caller == GOAL_LAST_JUMP_RETURN && call.arg[1] == GOAL_JUMP_ACTION;
    if (final_pole && (starts_dismount || goal.recorded)) {
        if (goal.recorded < sizeof goal.dismount / sizeof goal.dismount[0]) {
            call.due = sched_now_ns() + LAST_GOAL_JUMP_DELAY_NS;
            goal.dismount[goal.recorded++] = call;
            if (starts_dismount && trace_positions)
                msr_receipt("2P test: lead jumps from the final goal at %.2fs", sched_now_ns() / 1e9);
            return;
        }
    }
    play_goal_rider_call(cpu, &call);
}

// Dokan and WarpCube have one controller slot. Run their native entry states for each rider,
// holding the first inside before using the same exit sequence for both.
enum { PORTAL_CONTROLLER = 0x60, PORTAL_DESTINATION = 0x64, PIPE_ENTER = 0x3F270C,
       WORLD_PIPE_CONTROLLER = 0x64, WORLD_PIPE_READY = 0x3F15C4,
       BOX_ENTER = 0x3F2CF8, BOX_PREPARE_EXIT = 0x3F2D0C, MYSTERY_ENTER = 0x3F2D3C,
       PLAYER_BIND_SENSOR = 0x90, BOUND_STATE_VT = 0x3CC2BC, BOUND_TO_WAIT_STATE = 0xA0,
       BOUND_STATE_INTERFACE = 0x28,
       PIPE_RELEASE = 0x2F5DF8, PIPE_SIDE_RELEASE = 0x2F5D34, BOX_RELEASE = 0x319314,
       DOOR_ENTER = 0x3F2D14, DOOR_PREPARE_EXIT = 0x3F2D1C, HOUSE_GOAL_ENTER = 0x3F15EC,
       DOOR_WAIT_ANIMATION = 0x3BFB84, CANNON_ENTER = 0x3F2834 };
#define PIPE_EXIT_DELAY_NS 800000000ull
#define DOOR_EXIT_DELAY_NS 20000000ull
#define PORTAL_CAMERA_CUT_NS 300000000ull
// The first three values are passed by the generated pipe and warp-box hooks.
enum PortalKind {
    PORTAL_PIPE = 0, PORTAL_WARP_BOX = 1, PORTAL_WORLD_PIPE = 2,
    PORTAL_MYSTERY_BOX, PORTAL_WARP_DOOR, PORTAL_HOUSE_GOAL, PORTAL_CANNON
};
typedef struct {
    u64 due;
    u32 fn, arg, value[4];
    unsigned size;
    int release;
} PortalExitCall;
static struct {
    unsigned course;
    u32 entrance, receiver, first, second;
    u64 deadline, door_next_exit, camera_arrived;
    float first_start[3], exit_dx, exit_dz;
    enum PortalKind kind;
    int started, wait_for_other, first_inside, entering_second, departed, forced, previewed, camera_cut_pending;
    PortalExitCall exit_calls[12];
    unsigned queued, played;
} portal;
void F_0027A154(Cpu* c);
void F_002179B8(Cpu* c);
void F_00273000(Cpu* c);
static void portal_state(Cpu* cpu, u32 actor, u32 state);

static int portal_active(void) {
    return pipe_rider && portal.course == COURSE_ID && msr_coop_has_players();
}

int msr_coop_keep_actor_active(u32 clipping) {
    if (!msr_coop_has_players()) return 0;
    u32 actor = rd32(clipping);
    // Keep the entrance's model and sensors active until the pipe takes both players.
    if (actor == portal.entrance && portal.kind == PORTAL_PIPE && !portal.departed && portal_active())
        return 1;
    if (!in_heap(actor) || !actor_targets_player(rd32(actor)) ||
        g_mem[actor + 0x54] || g_mem[actor + 0x59]) return 0;

    if (enemy_in_camera(clipping)) return 1;

    // Keep nearby enemies active at the viewport edge for either player.
    const float activation_radius = 550.0f;
    float enemy[3], player[3];
    if (!player_position(actor, enemy)) return 0;
    return (player_alive(NULL, mario) && player_position(mario, player) &&
            distance_sq(enemy, player) < activation_radius * activation_radius) ||
           (player_alive(NULL, luigi) && player_position(luigi, player) &&
            distance_sq(enemy, player) < activation_radius * activation_radius);
}

static const char* portal_name(void) {
    switch (portal.kind) {
    case PORTAL_WARP_DOOR: return "warp door";
    case PORTAL_HOUSE_GOAL: return "Toad House door";
    case PORTAL_MYSTERY_BOX: return "mystery box";
    case PORTAL_WARP_BOX: return "warp box";
    case PORTAL_CANNON: return "cannon";
    case PORTAL_WORLD_PIPE: return "world warp pipe";
    default: return "pipe";
    }
}

int msr_coop_portal_reject(u32 entrance, u32 message, u32 sender) {
    if (!portal_active() || (message != 0x37 && message != 0x38)) return 0;
    u32 actor = tree_contact_player(sender);
    return actor && (entrance != portal.entrance || actor == pipe_rider || portal.second || portal.departed ||
                     !portal.wait_for_other || !player_alive(NULL, actor) ||
                     (portal.deadline && catch_up_time(sched_now_ns()) >= portal.deadline));
}

int msr_coop_portal_probe(u32 entrance, u32 message, u32 sender) {
    return portal_active() && portal.entrance == entrance && message == 0x37 &&
           tree_contact_player(sender) == other_player(pipe_rider);
}

static u32 portal_bind(Cpu* cpu, u32 receiver, u32 sender) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = receiver;
    guest.r[1] = sender;
    guest.r[14] = 0;
    F_002786A4(&guest);
    return guest.r[0];
}

static void portal_begin(Cpu* cpu, u32 entrance, u32 receiver, u32 controller, u32 actor,
                         enum PortalKind kind, const float start[3]) {
    memset(&portal, 0, sizeof portal);
    portal.course = COURSE_ID;
    portal.first = controller;
    portal.entrance = entrance;
    portal.receiver = receiver;
    portal.kind = kind;
    portal.wait_for_other = player_alive(cpu, other_player(actor));
    memcpy(portal.first_start, start, sizeof portal.first_start);
    pipe_rider = camera_leader = actor;
    leader_scene = COURSE_ID;
    lost_since = 0;
}

// ViewCtrlArea normally checks only player one's position before setting its ViewId.
u32 msr_coop_view_area(Cpu* cpu, u32 area) {
    if (!msr_coop_has_players() || !player_alive(NULL, luigi)) return 0;
    u32 pose = rd32(luigi + 0x14);
    if (!in_heap(pose)) return 0;
    Cpu guest = *cpu;
    guest.r[0] = area;
    guest.r[1] = pose + 4;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    msr_call_indirect(&guest, rd32(rd32(area) + 0xCu));
    return guest.r[0];
}

// The house checks its outside exit areas independently from its door actors.
u32 msr_coop_house_exit_area(Cpu* cpu, u32 result) {
    if (!msr_coop_has_players()) return result;
    if (portal_active() && (portal.kind == PORTAL_WARP_DOOR || portal.kind == PORTAL_HOUSE_GOAL)) return 0;
    if (result || !player_alive(cpu, luigi)) return result;
    u32 pose = rd32(luigi + 0x14);
    if (!in_heap(pose)) return result;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = 0x3B1A54u;  // KinopioHouseExitArea
    guest.r[1] = pose + 4;
    msr_call_indirect(&guest, 0x270418u);
    if (guest.r[0] && trace_positions)
        msr_receipt("2P test: %s reached the Toad House exit area at %.2fs",
                    player_name(luigi), sched_now_ns() / 1e9);
    return guest.r[0];
}

static int coop_door_enabled(u32 door, int goal_door) {
    return msr_coop_has_players() &&
           (goal_door ? house_course == COURSE_ID : in_heap(rd32(door + PORTAL_DESTINATION)));
}

// A subsequent bind must leave the first rider's controller in the door.
static int portal_join_on_contact(Cpu* cpu, u32 entrance, u32 message, u32 sender, u32 receiver) {
    if (message != 0x37 && message != 0x38) return -1;
    u32 actor = tree_contact_player(sender);
    if (!actor) return -1;
    if (!player_alive(cpu, actor) || msr_coop_portal_reject(entrance, message, sender)) return 0;
    if (!portal_active()) return -1;
    if (message == 0x37) return 1;
    portal.second = portal_bind(cpu, receiver, sender);
    if (!in_heap(portal.second)) { portal.second = 0; return 0; }
    if (portal.previewed) portal_cue.started = 0;
    if (trace_positions)
        msr_receipt("2P test: %s reached the %s at %.2fs (by contact)",
                    player_name(actor), portal_name(), sched_now_ns() / 1e9);
    return 1;
}

int msr_coop_door_contact(Cpu* cpu, u32 door, u32 message, u32 sender, u32 receiver, int goal_door) {
    if (!coop_door_enabled(door, goal_door)) return -1;
    return portal_join_on_contact(cpu, door, message, sender, receiver);
}

int msr_coop_cannon_contact(Cpu* cpu, u32 cannon, u32 message, u32 sender, u32 receiver) {
    if (!msr_coop_has_players()) return -1;
    return portal_join_on_contact(cpu, cannon, message, sender, receiver);
}

int msr_coop_cannon_begin(Cpu* cpu, u32 cannon, u32 sender, u32 receiver) {
    if (!msr_coop_has_players()) return 0;
    u32 actor = tree_contact_player(sender), controller = rd32(cannon + PORTAL_CONTROLLER);
    float pos[3];
    if (!actor || !in_heap(controller) || !player_position(actor, pos)) return 0;
    portal_begin(cpu, cannon, receiver, controller, actor, PORTAL_CANNON, pos);
    portal.started = 1;
    if (trace_positions)
        msr_receipt("2P test: %s reached the cannon at %.2fs", player_name(actor), sched_now_ns() / 1e9);
    return 1;
}

int msr_coop_door_begin(Cpu* cpu, u32 door, u32 sender, u32 receiver, int goal_door) {
    if (!coop_door_enabled(door, goal_door)) return 0;
    u32 actor = tree_contact_player(sender);
    u32 controller = rd32(door + (goal_door ? 0x64 : PORTAL_CONTROLLER));
    float pos[3];
    if (!actor || !in_heap(controller) || !player_position(actor, pos)) return 0;
    portal_begin(cpu, door, receiver, controller, actor, goal_door ? PORTAL_HOUSE_GOAL : PORTAL_WARP_DOOR, pos);
    portal.started = 1;   // the door's native handler starts the entry and prepares the exit
    if (trace_positions)
        msr_receipt("2P test: %s reached the %s at %.2fs",
                    player_name(actor), portal_name(), sched_now_ns() / 1e9);
    return 1;   // defer the native scene-wide input lock until departure
}

#ifdef __SWITCH__
u32 msr_coop_pipe_crouch(u32 sender, u32 native_crouch) {
    if (msr_coop_has_players() && tree_contact_player(sender) == luigi)
        return (second_pad_held & 0x6000u) != 0;
    return native_crouch;
}
#endif

int msr_coop_portal_touch(Cpu* cpu, u32 entrance, u32 sender, u32 receiver, int kind) {
    u32 actor = tree_contact_player(sender);
    if (!actor || (kind != PORTAL_WORLD_PIPE && !in_heap(rd32(entrance + PORTAL_DESTINATION)))) return 0;
    if (msr_coop_portal_reject(entrance, 0x38, sender)) return 1;
    float start[3];
    if (!player_alive(cpu, actor) || !player_position(actor, start)) return 0;
    u32 controller = portal_bind(cpu, receiver, sender);
    if (!in_heap(controller)) return 0;
    if (portal_active()) {
        portal.second = controller;
        if (portal.previewed) portal_cue.started = 0;
    } else {
        portal_begin(cpu, entrance, receiver, controller, actor, kind, start);
    }
    if (trace_positions) msr_receipt("2P test: %s reached the %s at %.2fs", player_name(actor),
                                     portal_name(), sched_now_ns() / 1e9);
    return 1;
}

static u32 portal_bind_player(Cpu* cpu, u32 actor, u32 receiver) {
    u32 sender = rd32(actor + PLAYER_BIND_SENSOR);
    u32 controller = rd32(actor + PLAYER_CLIMB_CONTROLLER);
    u32 bound_state = wait_state[actor == luigi] - BOUND_TO_WAIT_STATE;
    if (tree_contact_player(sender) != actor || !in_heap(controller) ||
        !in_heap(bound_state) || rd32(bound_state) != BOUND_STATE_VT) return 0;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    // Finish the player's side of a bind, as the collision callback at 0x376E28 does.
    // A controller alone can play an animation, but the player may still be able to jump.
    u32 previous = rd32(actor + PLAYER_BOUND_SENSOR);
    if (previous && previous != receiver) {
        guest.r[0] = actor;
        guest.r[14] = 0;
        msr_call_indirect(&guest, rd32(PLAYER_VTABLE + 0x6C));
    }
    wr32(controller + 0x30, 0);
    wr8(controller + 0x34, 0);
    wr8(controller + 0x35, 0);
    wr8(controller + 0x36, 0);
    controller = portal_bind(cpu, receiver, sender);
    if (!in_heap(controller)) return 0;
    wr32(actor + PLAYER_BOUND_SENSOR, receiver);
    set_player_state(actor, bound_state + BOUND_STATE_INTERFACE);
    return controller;
}

static void portal_preview(u64 now) {
    u32 other = other_player(pipe_rider);
    float pos[3];
    if (!player_position(other, pos)) return;
    portal.previewed = 1;
    memset(&portal_cue, 0, sizeof portal_cue);
    memcpy(portal_cue.from, pos, sizeof pos);
    memcpy(portal_cue.to, portal.first_start, sizeof portal_cue.to);
    portal_cue.from[1] += player_head_height(other);
    portal_cue.to[1] += 52.0f;
    portal_cue.character = (other == luigi) ^ p1_is_luigi;
    portal_cue.course = COURSE_ID;
    portal_cue.started = now;
}

static void portal_attach_other(Cpu* cpu, int catch_up) {
    u32 other = other_player(pipe_rider);
    portal.second = portal_bind_player(cpu, other, portal.receiver);
    if (!portal.second) return;
    if (catch_up) {
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        place_bound_player(&guest, portal.second, portal.first_start);
    } else if (portal.previewed) {
        portal_cue.started = 0;
    }
    portal.forced = catch_up;
    if (trace_positions) {
        const char* action = catch_up ? "brought to" : "reached";
        msr_receipt("2P test: %s %s the %s at %.2fs%s", player_name(other), action,
                    portal_name(), sched_now_ns() / 1e9, catch_up ? "" : " (by contact)");
    }
}

static int portal_wait_for_partner(Cpu* cpu, u64 now) {
    u64 catch_up_now = catch_up_time(now);
    if (!portal.first_inside) {
        portal.first_inside = 1;
        if (portal.wait_for_other && !portal.second && player_alive(cpu, other_player(pipe_rider))) {
            portal.deadline = catch_up_now + COOP_GRACE_NS;
            if (trace_positions) msr_receipt("2P test: %s grace period started at %.2fs", portal_name(), now / 1e9);
        }
    }
    if (portal.second || !portal.deadline) return 0;
    if (player_alive(cpu, other_player(pipe_rider))) {
        if (catch_up_now < portal.deadline) {
            if (!portal.previewed && portal.deadline - catch_up_now <= PORTAL_CUE_NS) portal_preview(catch_up_now);
            return 1;
        }
        portal_attach_other(cpu, 1);
    } else if (portal.previewed) {
        portal_cue.started = 0;
    }
    return 0;
}

u32 msr_coop_cannon_entry_done(Cpu* cpu, u32 done, u32 cannon) {
    if (!done || !portal_active() || portal.kind != PORTAL_CANNON || portal.entrance != cannon || portal.departed)
        return done;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    if (!portal.first_inside || portal.entering_second) {
        guest.r[0] = rd32(cannon + PORTAL_CONTROLLER);
        F_002179B8(&guest);
    }
    if (portal_wait_for_partner(cpu, sched_now_ns())) return 0;
    if (portal.second && !portal.entering_second) {
        portal.entering_second = 1;
        wr32(cannon + PORTAL_CONTROLLER, portal.second);
        portal_state(&guest, cannon, CANNON_ENTER);
        return 0;
    }
    wr32(cannon + PORTAL_CONTROLLER, portal.first);
    portal.departed = 1;
    guest.r[14] = 0;
    F_00278614(&guest);
    return done;
}

static int mystery_entry(u32 box) {
    return portal_active() && portal.kind == PORTAL_MYSTERY_BOX && portal.entrance == box && !portal.departed;
}

// Preserve WarpPorter's native rider slot until the other player's entry animation begins.
// Its ordinary second bind starts the return trip, so route the partner through the entry instead.
int msr_coop_mystery_contact(Cpu* cpu, u32 box, u32 message, u32 sender, u32 receiver) {
    if (message != 0x37 && message != 0x38) return -1;
    u32 actor = tree_contact_player(sender);
    if (!actor) return -1;
    if (msr_coop_portal_reject(box, message, sender)) return 0;
    if (!in_heap(rd32(box + PORTAL_CONTROLLER))) return -1;
    if (!mystery_entry(box) || receiver != portal.receiver) return 0;
    if (message == 0x37) return 1;
    portal.second = portal_bind(cpu, receiver, sender);
    if (!in_heap(portal.second)) {
        portal.second = 0;
        return 0;
    }
    if (portal.previewed) portal_cue.started = 0;
    if (trace_positions) msr_receipt("2P test: %s reached the mystery box at %.2fs (by contact)",
                                     player_name(actor), sched_now_ns() / 1e9);
    return 1;
}

void msr_coop_mystery_begin(Cpu* cpu, u32 box, u32 sender, u32 receiver) {
    u32 actor = tree_contact_player(sender), controller = rd32(box + PORTAL_CONTROLLER);
    float pos[3];
    if (!actor || g_mem[box + 0x90] || !in_heap(controller) || !player_position(actor, pos)) return;
    portal_begin(cpu, box, receiver, controller, actor, PORTAL_MYSTERY_BOX, pos);
    if (trace_positions) msr_receipt("2P test: %s reached the mystery box at %.2fs", player_name(actor), sched_now_ns() / 1e9);
}

static u32 mystery_rider(u32 controller) {
    if (!msr_coop_has_players() || !controller) return 0;
    if (controller == rd32(mario + PLAYER_CLIMB_CONTROLLER)) return mario;
    if (controller == rd32(luigi + PLAYER_CLIMB_CONTROLLER)) return luigi;
    return 0;
}

static void mystery_release(Cpu* guest, u32 controller, u32 params) {
    guest->r[0] = guest->r[13];
    wr32(guest->r[0], controller);
    guest->r[1] = params;
    guest->r[14] = 0;
    F_00273000(guest);
}

// WarpPorter has one native controller slot. Bring the partner into the timed room
// on the same frame so camera catch-up cannot pull the rider back out before the timer ends.
// On the return trip, play the jump and release the partner alongside the native rider.
void msr_coop_mystery_move(Cpu* cpu, u32 box, u32 primary_controller, u32 velocity, int entering) {
    u32 rider = mystery_rider(primary_controller);
    if (!rider) return;
    if (entering && portal_active() && portal.kind == PORTAL_MYSTERY_BOX && portal.entrance == box && !portal.second) return;
    u32 partner = other_player(rider);
    u32 receiver = rd32(rider + PLAYER_BOUND_SENSOR);
    float pos[3];
    if (!in_heap(receiver) || !player_alive(cpu, partner)) return;
    if (entering) {
        memcpy(pos, g_mem + box + 0x74u, sizeof pos);  // the room's native drop position
    } else if (!player_position(rider, pos)) {
        return;
    }
    u32 controller = rd32(partner + PLAYER_CLIMB_CONTROLLER);
    if (rd32(partner + PLAYER_BOUND_SENSOR) != receiver)
        controller = portal_bind_player(cpu, partner, receiver);
    if (!in_heap(controller)) return;

    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = guest.r[13];
    guest.r[1] = box;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x27A5D4u);  // the box's forward direction
    float forward[3];
    memcpy(forward, g_mem + guest.r[13], sizeof forward);
    float length = hypotf(forward[0], forward[2]);
    pos[0] -= length > 0.01f ? 80.0f * forward[2] / length : 80.0f;
    if (length > 0.01f) pos[2] += 80.0f * forward[0] / length;
    place_bound_player(&guest, controller, pos);

    guest.r[0] = controller;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x2695B0u);  // show the rider
    guest.r[0] = controller;
    guest.r[1] = cpu->r[13] + (entering ? 0 : 0x10u);  // native Fall or Jump descriptor
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x27303Cu);
    guest.r[0] = controller;
    guest.r[1] = velocity;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x273048u);
    if (!entering) mystery_release(&guest, controller, 0x42FF88u);  // native jump release parameters
    if (trace_positions)
        msr_receipt("2P test: %s and %s %s the mystery box at %.2fs",
                    player_name(rider), player_name(partner), entering ? "enter" : "exit", sched_now_ns() / 1e9);
}

void msr_coop_mystery_room_release(Cpu* cpu, u32 controller_slot) {
    if (portal_active() && portal.kind == PORTAL_MYSTERY_BOX &&
        controller_slot == portal.entrance + PORTAL_CONTROLLER) pipe_rider = 0;
    u32 rider = mystery_rider(rd32(controller_slot));
    if (!rider) return;
    u32 partner = other_player(rider);
    u32 receiver = rd32(rider + PLAYER_BOUND_SENSOR);
    u32 controller = rd32(partner + PLAYER_CLIMB_CONTROLLER);
    if (!in_heap(receiver) || rd32(partner + PLAYER_BOUND_SENSOR) != receiver || !in_heap(controller)) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    mystery_release(&guest, controller, 0);
}

static void portal_state(Cpu* cpu, u32 actor, u32 state) {
    cpu->r[0] = actor;
    cpu->r[1] = state;
    cpu->r[14] = 0;
    F_00280608(cpu);
}

int msr_coop_mystery_delay_wipe(u32 box) {
    return mystery_entry(box);
}

u32 msr_coop_mystery_entry_done(Cpu* cpu, u32 done, u32 box) {
    if (!done || !mystery_entry(box)) return done;
    u64 now = sched_now_ns();
    if ((!portal.first_inside || portal.entering_second) && trace_positions)
        msr_receipt("2P test: %s is inside the mystery box at %.2fs",
                    player_name(portal.entering_second ? other_player(pipe_rider) : pipe_rider), now / 1e9);
    if (portal_wait_for_partner(cpu, now)) return 0;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    if (portal.second && !portal.entering_second) {
        portal.entering_second = 1;
        wr32(box + PORTAL_CONTROLLER, portal.second);
        portal_state(&guest, box, MYSTERY_ENTER);
        return 0;
    }
    wr32(box + PORTAL_CONTROLLER, portal.first);
    portal.departed = 1;
    guest.r[0] = 0x3BFC5Cu;
    guest.r[1] = 10;
    msr_call_indirect(&guest, 0x257A34u);  // WarpPorter's native departure wipe
    if (trace_positions) msr_receipt("2P test: mystery box travel started at %.2fs (%s)", now / 1e9,
                                     portal.second ? portal.forced ? "catch-up" : "both arrived" : "one rider");
    return 1;
}

static void portal_look_for_warp_partner(Cpu* cpu) {
    if ((portal.kind != PORTAL_WARP_BOX && portal.kind != PORTAL_MYSTERY_BOX) || !portal.first_inside || !portal.deadline || portal.second || portal.departed ||
        catch_up_time(sched_now_ns()) >= portal.deadline) return;
    u32 other = other_player(pipe_rider);
    float pos[3], box[3];
    if (!player_alive(cpu, other) || !player_position(other, pos) || !player_position(portal.entrance, box)) return;
    float dx = pos[0] - box[0], dy = pos[1] - box[1], dz = pos[2] - box[2];
    // The first rider changes the box's sensor state. Admit the partner when their body
    // still overlaps the entrance, including when the native bind message was missed.
    if (dy >= -45.0f && dy <= 165.0f && dx * dx + dz * dz <= 165.0f * 165.0f)
        portal_attach_other(cpu, 0);
}

static void portal_finish(void) {
    if (trace_positions) msr_receipt("2P test: %s ride completed at %.2fs", portal_name(),
                                     sched_now_ns() / 1e9);
    pipe_rider = 0;
}

// The cannon aims and moves its camera once. Repeat only the controller actions
// that launch, carry, animate and release the other rider.
void msr_coop_cannon_call(Cpu* cpu, u32 cannon, u32 controller, u32 arg, u32 fn, int release) {
    if (!portal_active() || portal.kind != PORTAL_CANNON || portal.entrance != cannon || !portal.departed ||
        controller != (release ? cannon + PORTAL_CONTROLLER : portal.first)) return;
    if (in_heap(portal.second)) {
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        guest.r[0] = portal.second;
        guest.r[1] = arg;
        guest.r[14] = 0;
        if (release) {
            guest.r[0] = guest.r[13];
            wr32(guest.r[0], portal.second);
        }
        msr_call_indirect(&guest, fn);
        if (trace_positions && fn == 0x2695B0u)
            msr_receipt("2P test: both players launched from the cannon at %.2fs", sched_now_ns() / 1e9);
    }
    if (release) portal_finish();
}

static void portal_exit_offset(float pos[3]) {
    pos[0] -= 80.0f * portal.exit_dz;
    pos[2] += 80.0f * portal.exit_dx;
}

static int warp_door_exiting(u32 door) {
    return portal_active() && portal.kind == PORTAL_WARP_DOOR && portal.departed && door == portal.entrance;
}

int msr_coop_door_keep_exit_camera(u32 door) {
    return warp_door_exiting(door) && portal.door_next_exit;
}

void msr_coop_portal_camera_cut(u32 camera) {
    if (!portal.camera_cut_pending || portal.course != COURSE_ID) return;
    portal.camera_cut_pending = 0;
    // The destination CameraArea is active. Use the native camera's cut flag
    // to skip the interpolation from the room we just left.
    wr8(camera + 0x41, 1);
    memset(frame_shift, 0, sizeof frame_shift);
    frame_back = 0;
    if (trace_positions) msr_receipt("2P test: %s camera cut at %.2fs", portal_name(), sched_now_ns() / 1e9);
}

u32 msr_coop_portal_camera_blend(u32 frames) {
    // The destination can select its own camera a few frames after placement.
    if (portal.camera_arrived && portal.course == COURSE_ID &&
        sched_now_ns() - portal.camera_arrived < PORTAL_CAMERA_CUT_NS) return 0;
    return frames;
}

void msr_coop_door_exit_offset(Cpu* cpu, u32 door) {
    if (!warp_door_exiting(door) || !portal.door_next_exit) return;
    float pos[3];
    if (!player_position(other_player(pipe_rider), pos)) return;
    portal_exit_offset(pos);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    place_bound_player(&guest, portal.second, pos);
}

int msr_coop_door_exit_released(Cpu* cpu, u32 door) {
    if (!warp_door_exiting(door)) return 0;
    if (!portal.second || portal.door_next_exit) {
        portal_finish();
        return 0;
    }
    // Keep the exit camera and the door's native scene lock for the second walk-out.
    portal.door_next_exit = sched_now_ns() + DOOR_EXIT_DELAY_NS;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = rd32(door + PORTAL_DESTINATION);
    guest.r[1] = DOOR_WAIT_ANIMATION;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x27F23Cu);
    return 1;
}

int msr_coop_door_exit_wait(Cpu* cpu, u32 door) {
    if (!warp_door_exiting(door) || !portal.door_next_exit || rd32(door + PORTAL_CONTROLLER)) return 0;
    if (sched_now_ns() >= portal.door_next_exit) {
        // Run the native exit states again so the door itself opens for the partner.
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        wr32(door + PORTAL_CONTROLLER, portal.second);
        portal_state(&guest, door, DOOR_PREPARE_EXIT);
    }
    return 1;
}

static void portal_play_exit(Cpu* cpu, const PortalExitCall* call) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    if (call->release && portal.kind == PORTAL_PIPE) {
        float pos[3];
        if (player_position(other_player(pipe_rider), pos)) {
            portal_exit_offset(pos);
            place_bound_player(&guest, portal.second, pos);
            if (trace_positions) msr_receipt("2P test: %s moves sideways at pipe release at %.2fs",
                                             player_name(other_player(pipe_rider)), sched_now_ns() / 1e9);
        }
    }
    guest.r[0] = portal.second;
    guest.r[1] = call->arg;
    guest.r[14] = 0;
    if (call->size) {
        guest.r[1] = guest.r[13] + 0x20u;
        memcpy(g_mem + guest.r[1], call->value, call->size);
    }
    if (call->release) {
        guest.r[0] = guest.r[13];
        wr32(guest.r[0], portal.second);
    }
    msr_call_indirect(&guest, call->fn);
    if (trace_positions && call->fn == 0x2695B0u)
        msr_receipt("2P test: %s appears at the %s exit at %.2fs",
                    player_name(other_player(pipe_rider)), portal_name(), sched_now_ns() / 1e9);
    if (call->release) portal_finish();
}

static u32 portal_controller_offset(void) {
    if (portal.kind == PORTAL_WORLD_PIPE) return WORLD_PIPE_CONTROLLER;
    return portal.kind == PORTAL_HOUSE_GOAL ? 0x64 : PORTAL_CONTROLLER;
}

static u32 portal_entry_state(void) {
    switch (portal.kind) {
    case PORTAL_WORLD_PIPE: return WORLD_PIPE_READY;
    case PORTAL_WARP_BOX: return BOX_ENTER;
    case PORTAL_WARP_DOOR: return DOOR_ENTER;
    case PORTAL_HOUSE_GOAL: return HOUSE_GOAL_ENTER;
    default: return PIPE_ENTER;
    }
}

// The scene keeps updating during the boss intro, when player input is disabled.
void msr_coop_pipe_exits(Cpu* cpu) {
    if (portal.played >= portal.queued || !portal_active()) return;
    u64 now = sched_now_ns();
    while (portal.played < portal.queued && portal.exit_calls[portal.played].due <= now)
        portal_play_exit(cpu, &portal.exit_calls[portal.played++]);
}

static void portal_frame(Cpu* cpu) {
    if (!portal_active()) return;
    if (portal.kind == PORTAL_HOUSE_GOAL || portal.kind == PORTAL_WARP_DOOR || portal.kind == PORTAL_CANNON) return;
    if (portal.kind == PORTAL_MYSTERY_BOX) {
        portal_look_for_warp_partner(cpu);
        return;
    }
    if (portal.started) {
        portal_look_for_warp_partner(cpu);
        return;
    }
    portal.started = 1;
    wr32(portal.entrance + portal_controller_offset(), portal.first);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = portal.entrance;
    guest.r[14] = 0;
    F_0027A154(&guest);
    if (portal.kind == PORTAL_WARP_BOX) {
        u32 exit = rd32(portal.entrance + PORTAL_DESTINATION);
        guest.r[0] = exit;
        guest.r[14] = 0;
        F_0027A154(&guest);
        portal_state(&guest, exit, BOX_PREPARE_EXIT);
    }
    portal_state(&guest, portal.entrance, portal_entry_state());
}

int msr_coop_warp_show_entry(u32 entrance) {
    return portal_active() && portal.entrance == entrance && !portal.departed;
}

u32 msr_coop_portal_entry_done(Cpu* cpu, u32 done, u32 entrance) {
    if (!done || !portal_active() || portal.entrance != entrance || portal.departed) return done;
    u64 now = sched_now_ns();
    const char* name = portal_name();
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    if (!portal.first_inside || portal.entering_second) {
        guest.r[0] = portal.entering_second ? portal.second : portal.first;
        F_002179B8(&guest);
        if (trace_positions) msr_receipt("2P test: %s is inside the %s at %.2fs",
                                         player_name(portal.entering_second ? other_player(pipe_rider) : pipe_rider),
                                         name, now / 1e9);
    }
    if (portal_wait_for_partner(cpu, now)) return 0;
    u32 controller_offset = portal_controller_offset();
    if (portal.second && !portal.entering_second) {
        portal.entering_second = 1;
        wr32(entrance + controller_offset, portal.second);
        portal_state(&guest, entrance, portal_entry_state());
        return 0;
    }
    if (portal.kind == PORTAL_PIPE && portal.second && pipe_rider == luigi) {
        u32 first = portal.first;
        portal.first = portal.second;
        portal.second = first;
        pipe_rider = camera_leader = mario;
    }
    wr32(entrance + controller_offset, portal.first);
    portal.departed = 1;
    if (portal.second && portal.kind != PORTAL_HOUSE_GOAL && portal.kind != PORTAL_WORLD_PIPE) {
        guest.r[0] = guest.r[13];
        guest.r[1] = rd32(entrance + PORTAL_DESTINATION);
        guest.r[14] = 0;
        msr_call_indirect(&guest, 0x27A5D4u);
        float direction[3];
        memcpy(direction, g_mem + guest.r[13], sizeof direction);
        float length = hypotf(direction[0], direction[2]);
        portal.exit_dx = length > 0.01f ? direction[0] / length : view_x;
        portal.exit_dz = length > 0.01f ? direction[2] / length : view_z;
    }
    guest.r[14] = 0;
    F_00278614(&guest);
    if (trace_positions) msr_receipt("2P test: %s travel started at %.2fs (%s)", name, now / 1e9,
                                     portal.second ? portal.forced ? "catch-up" : "both arrived" : "one rider");
    return 1;
}

u32 msr_coop_warp_primary_position(u32 controller, u32 pos, u32 caller, u32 sp) {
    if (caller != 0x34DBE8 || !portal_active() || portal.kind != PORTAL_WARP_BOX || !portal.second ||
        controller != portal.first || pipe_rider != luigi) return pos;
    float shifted[3];
    memcpy(shifted, g_mem + pos, sizeof shifted);
    portal_exit_offset(shifted);
    u32 scratch = sp - 0x20u;
    memcpy(g_mem + scratch, shifted, sizeof shifted);
    return scratch;
}

void msr_coop_portal_mirror(Cpu* cpu, u32 controller, u32 arg, u32 caller, u32 fn) {
    if (!portal_active() || !portal.departed || portal.kind == PORTAL_MYSTERY_BOX ||
        portal.kind == PORTAL_HOUSE_GOAL || portal.kind == PORTAL_CANNON) return;
    if (controller == portal.first && ((portal.kind == PORTAL_PIPE && caller == 0x2F61BC) ||
        (portal.kind == PORTAL_WARP_DOOR && caller == 0x3199EC))) {
        portal.camera_cut_pending = 1;
        portal.camera_arrived = sched_now_ns();
        // Teleport the hidden partner on the same frame. The exit animation still
        // starts on its own timer, with both players already in the destination room.
        if (portal.second) {
            float pos[3];
            memcpy(pos, g_mem + arg, sizeof pos);
            Cpu guest = *cpu;
            guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
            place_bound_player(&guest, portal.second, pos);
        }
    }
    if (portal.kind == PORTAL_WARP_DOOR) {
        if (trace_positions && caller == 0x3199B0 && controller == (portal.door_next_exit ? portal.second : portal.first))
            msr_receipt("2P test: %s appears at the %s exit at %.2fs",
                        player_name(portal.door_next_exit ? other_player(pipe_rider) : pipe_rider),
                        portal_name(), sched_now_ns() / 1e9);
        return;
    }
    int release = caller == PIPE_RELEASE || caller == PIPE_SIDE_RELEASE || caller == BOX_RELEASE;
    if (controller != (release ? portal.entrance + PORTAL_CONTROLLER : portal.first)) return;
    if (!in_heap(portal.second)) {
        if (release) portal_finish();
        return;
    }
    unsigned size = 0;
    switch (caller) {
    case 0x2F61BC: case 0x34DBE8: case 0x2F5DEC: case 0x34DC0C: case 0x319308:
        size = 3 * sizeof(u32);
        break;
    case 0x2F61C8: case 0x34DC00:
        size = 4 * sizeof(u32);
        break;
    case 0x2F6200: case 0x2F5CF8: case 0x2F5D58: case 0x31928C:
        size = 2 * sizeof(u32);
        break;
    case 0x2F61D4: case 0x2F5CD0: case 0x2F5D1C: case 0x319294:
    case PIPE_RELEASE: case PIPE_SIDE_RELEASE: case BOX_RELEASE:
        break;
    default:
        return;
    }
    PortalExitCall call = {.fn = fn, .arg = arg, .size = size, .release = release};
    if (size) {
        memcpy(call.value, g_mem + arg, size);
        if (fn == 0x2698A4u && portal.kind == PORTAL_WARP_BOX && pipe_rider == mario) {
            float shifted[3];
            memcpy(shifted, call.value, sizeof shifted);
            portal_exit_offset(shifted);
            memcpy(call.value, shifted, sizeof shifted);
        }
    }
    u64 now = sched_now_ns();
    if (trace_positions && fn == 0x2695B0u)
        msr_receipt("2P test: %s appears at the %s exit at %.2fs", player_name(pipe_rider),
                    portal_name(), now / 1e9);
    if (portal.kind == PORTAL_WARP_BOX) {
        portal_play_exit(cpu, &call);
    } else if (portal.queued < sizeof portal.exit_calls / sizeof portal.exit_calls[0]) {
        // Native pipe exit calls use temporary vectors. Replay their values after the lead player.
        call.due = now + PIPE_EXIT_DELAY_NS;
        portal.exit_calls[portal.queued++] = call;
    }
}

// Each Rope has one bind point, one rider and one balancing state machine. In co-op its factory
// makes a second instance in the same allocation, with its own sensors, rider and movement.
// Only the original draws and owns the end posts. Its model follows the second instance when
// player two is the only rider.
enum { ROPE_VT = 0x3D21D4, ROPE_LINK = 0x13C, ROPE_STRIDE = 0x140,
       ROPE_LANDING_CHECK_RETURN = 0x2D85CC, ROPE_BIND_RETURN = 0x2D926C,
       ROPE_SENDER = 0x110, ROPE_RIDER = 0x114, ROPE_MATRIX = 0xB0, ROPE_END_WIDTHS = 0xA8 };
void F_002D94F8(Cpu* c);
void F_002D8F34(Cpu* c);
void F_001CD874(Cpu* c);

static u32 rope_partner(u32 rope) {
    if (!test_enabled() || !in_heap(rope) || rd32(rope) != ROPE_VT) return 0;
    u32 partner = rd32(rope + ROPE_LINK);
    return (partner == rope + ROPE_STRIDE || partner == rope - ROPE_STRIDE) && in_heap(partner) &&
           rd32(partner) == ROPE_VT && rd32(partner + ROPE_LINK) == rope ? partner : 0;
}

u32 msr_coop_rope_size(u32 size) {
    return test_enabled() ? 2 * ROPE_STRIDE : size;
}

void msr_coop_rope_construct(Cpu* cpu, u32 rope, u32 name) {
    if (!test_enabled() || !in_heap(rope)) return;
    Cpu saved = *cpu;
    u32 second = rope + ROPE_STRIDE;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[0] = second;
    cpu->r[1] = name;
    cpu->r[14] = 0;
    F_002D94F8(cpu);
    *cpu = saved;
    wr32(rope + ROPE_LINK, second);
    wr32(second + ROPE_LINK, rope);
}

void msr_coop_rope_init(Cpu* cpu, u32 rope, u32 args) {
    u32 partner = rope_partner(rope);
    if (partner <= rope) return;
    Cpu saved = *cpu;
    cpu->r[13] = (cpu->r[13] - 0x200u) & ~7u;
    cpu->r[0] = partner;
    cpu->r[1] = args;
    cpu->r[14] = 0;
    F_002D8F34(cpu);
    *cpu = saved;
    if (trace_positions) {
        float start[3], end[3];
        if (player_position(rope, start)) {
            memcpy(end, g_mem + rope + 0x6C, sizeof end);
            msr_receipt("2P test: rope %08X %08X from %.0f %.0f %.0f to %.0f %.0f %.0f",
                        rope, partner, start[0], start[1], start[2], end[0], end[1], end[2]);
        }
    }
}

int msr_coop_rope_skip_posts(u32 rope) {
    u32 original = rope_partner(rope);
    if (!original || original > rope) return 0;
    memcpy(g_mem + rope + ROPE_END_WIDTHS, g_mem + original + ROPE_END_WIDTHS, 2 * sizeof(float));
    return 1;
}

int msr_coop_rope_hidden(u32 rope) {
    u32 original = rope_partner(rope);
    return original && original < rope;
}

void msr_coop_rope_model(Cpu* cpu, u32 rope) {
    u32 partner = rope_partner(rope);
    if (partner <= rope) return;
    u32 anchor = !rd32(rope + ROPE_RIDER) && rd32(partner + ROPE_RIDER) ? partner : rope;
    Cpu saved = *cpu;
    cpu->r[0] = rope;
    cpu->r[1] = anchor + ROPE_MATRIX;
    cpu->r[2] = 0;
    cpu->r[14] = 0;
    F_001CD874(cpu);
    *cpu = saved;
}

int msr_coop_rope_ignore(u32 rope, u32 sender) {
    u32 partner = rope_partner(rope);
    if (!partner) return 0;
    u32 actor = tree_contact_player(sender);
    return partner < rope ? !actor || actor != luigi : actor && actor != mario;
}

u32 msr_coop_rope_player_pos(u32 fallback, u32 rope) {
    u32 partner = rope_partner(rope);
    if (!partner || !msr_coop_has_players()) return fallback;
    u32 pose = rd32((partner < rope ? luigi : mario) + 0x14);
    return in_heap(pose) ? pose + 4 : fallback;
}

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
#define P2_FILE_MAGIC "SM3DLP2F"
enum { GAME_DATA_GET = 0x2913C4, COURSE_STATUS_GET = 0x25BB58, START_FORM_GET = 0x25B784,
       SELECTED_BROTHER_GET = 0x277CE4,
       GOAL_COURSES = 256, MARIO_CLEAR_KEY = 0x16B5BC, LUIGI_CLEAR_KEY = 0x16B5AC, SET_COURSE_FLAG = 0x25B824 };
extern char msr_save_dir[512];
extern void (*msr_save_written)(void);
int msr_coop_form_override = -1;
int msr_coop_start_form(void) { return msr_coop_form_override; }
static int p2_record[P2_SLOTS];    // -1 none
static u8 goal_flag_winner[P2_SLOTS][GOAL_COURSES];   // 1 Mario, 2 Luigi, 0 use the game's choice
static u8 reserve_saved[P2_SLOTS];  // second shared reserve item, 0 empty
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

int msr_coop_solo_uses_mario(Cpu* cpu, u32 save_record) {
    // Retain the saved co-op preference for the next two-player session.
    return !test_enabled() && in_heap(save_record) && g_mem[save_record + 0x10] &&
           !guest_call0(cpu, 0x326F2Cu);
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
    fwrite(goal_flag_winner, 1, sizeof goal_flag_winner, f);
    fwrite(reserve_saved, 1, sizeof reserve_saved, f);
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
    if (fread(in, 1, sizeof in, f) == sizeof in && !memcmp(in, P2_FILE_MAGIC, 8)) {
        for (int k = 0; k < P2_SLOTS; k++) p2_record[k] = in[8 + k] <= 6 ? in[8 + k] : -1;
        // The optional extension follows the original 16-byte power-up record.
        if (fread(goal_flag_winner, 1, sizeof goal_flag_winner, f) != sizeof goal_flag_winner)
            memset(goal_flag_winner, 0, sizeof goal_flag_winner);
        if (fread(reserve_saved, 1, sizeof reserve_saved, f) != sizeof reserve_saved)
            memset(reserve_saved, 0, sizeof reserve_saved);
        for (int k = 0; k < P2_SLOTS; k++)
            if (reserve_saved[k] > 6) reserve_saved[k] = 0;
    }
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

// The primary reserve stays in GameData. The other item follows the native course
// status and is copied to the co-op file wherever the game saves its own reserve.
enum { RESERVE_ITEM = 8, RESERVE_ACTIVE = 0x20, RESERVE_TYPES = 6, RESERVE_RANKS = 0x3EFAB4 };
static struct {
    u32 status;
    int slot, promoted;
    u8 second;
} reserve_live;
static struct {
    u32 hud, model;
} reserve_hud;
u32 msr_item_live(void);

static int reserve_save_slot(void) {
    u32 data = active_save_data();
    return data && rd32(data + 8) < P2_SLOTS ? (int)rd32(data + 8) : -1;
}

static unsigned reserve_rank(unsigned item) {
    return rd32(RESERVE_RANKS + 4 * item);
}

int msr_coop_reserve_models(void) {
    return test_enabled();
}

void msr_coop_reserve_file_event(unsigned dst, unsigned src) {
    if (dst >= P2_SLOTS) return;
    p2_forms_load();
    reserve_saved[dst] = src < P2_SLOTS ? reserve_saved[src] : 0;
}

void msr_coop_reserve_reset(u32 status) {
    if (reserve_live.status == status) reserve_live.status = 0;
}

u32 msr_coop_reserve_begin(u32 status, u32 primary) {
    int slot = reserve_save_slot();
    if (!test_enabled() || slot < 0) return primary;
    p2_forms_load();
    reserve_live.status = status;
    reserve_live.slot = slot;
    reserve_live.second = reserve_saved[slot];
    reserve_live.promoted = 0;
    if (primary || !reserve_live.second) return primary;
    // Solo can spend the native item while the co-op backup is still in the save.
    primary = reserve_live.second;
    reserve_live.second = 0;
    reserve_live.promoted = 1;
    return primary;
}

static int reserve_in_course(u32 status) {
    return test_enabled() && status && status == reserve_live.status && rd32(status + RESERVE_ACTIVE);
}

void msr_coop_reserve_save(u32 record) {
    if (test_enabled() && reserve_live.status && record == active_save_record() &&
        reserve_live.slot == reserve_save_slot())
        reserve_saved[reserve_live.slot] = reserve_live.second;
}

void msr_coop_reserve_on_miss(u32 primary) {
    if (!test_enabled() || !reserve_live.status || !reserve_live.promoted) return;
    u32 record = active_save_record();
    if (!record || reserve_live.slot != reserve_save_slot()) return;
    // Once slot two has advanced, a restart must not bring back the spent front item.
    wr8(record + RESERVE_ITEM, (u8)primary);
    reserve_saved[reserve_live.slot] = reserve_live.second;
}

static int reserve_uses_second(unsigned primary, unsigned second) {
    return primary && primary <= RESERVE_TYPES &&
           (!second || reserve_rank(second) <= reserve_rank(primary));
}

u32 msr_coop_reserve_compare(u32 primary, u32 incoming) {
    u32 status = msr_item_live();
    if (!reserve_in_course(status) || !primary || primary > RESERVE_TYPES) return primary;
    unsigned second = reserve_live.second;
    if (second && (incoming == primary || incoming == second)) return incoming;
    return reserve_uses_second(primary, second) ? second : primary;
}

int msr_coop_reserve_store(u32 item) {
    u32 status = msr_item_live();
    if (!reserve_in_course(status) || !item) return 0;
    unsigned primary = rd32(status + RESERVE_ITEM), second = reserve_live.second;
    item = item > RESERVE_TYPES ? RESERVE_TYPES : item;
    int use_second = reserve_uses_second(primary, second);
    unsigned replaced = use_second ? second : primary;
    if (replaced && replaced <= RESERVE_TYPES && reserve_rank(item) < reserve_rank(replaced)) return 1;
    if (!use_second) return 0;
    reserve_live.second = (u8)item;
    if (trace_positions)
        msr_receipt("2P test: stocked reserve slot two with item %u (primary %u) at %.2fs",
                    item, primary, sched_now_ns() / 1e9);
    return 1;
}

static void reserve_guest_call(Cpu* cpu, u32 address, u32 first, u32 second) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = first;
    guest.r[1] = second;
    guest.r[14] = 0;
    msr_call_indirect(&guest, address);
}

unsigned msr_take_reserve_owner(void);

int msr_coop_reserve_choose_recipient(Cpu* cpu, u32 item) {
    unsigned owner = msr_take_reserve_owner();
    reserve_recipient = 0;
    reserve_drop_cpu = NULL;
    // P-Wing uses its own confirmation and course transition instead of a dropped actor.
    if (!owner || !item || item >= RESERVE_TYPES || !msr_coop_has_players()) return 1;
    u32 actor = owner == 2 ? luigi : mario;
    if (!player_alive(cpu, actor)) return 0;
    reserve_recipient = actor;
    reserve_drop_cpu = cpu;
    return 1;
}

void msr_coop_reserve_finish_placement(u32 position, u32 item) {
    if (reserve_recipient) {
        float spawn[3], forward[3] = {0}, p[3];
        memcpy(spawn, g_mem + position, sizeof spawn);
        // The movement component supplies the direction for the game's drop rotation.
        u32 player_data = rd32(reserve_recipient + 0x74);
        u32 movement = in_heap(player_data) ? rd32(player_data) : 0;
        if (in_heap(movement)) memcpy(forward, g_mem + movement + 0x0c, sizeof forward);
        // Keep the native drop height and move it ahead of the requesting player.
        forward[1] = 0.0f;
        if (normalize3(forward)) {
            spawn[0] += 90.0f * forward[0];
            spawn[2] += 90.0f * forward[2];
            memcpy(g_mem + position, spawn, sizeof spawn);
        }
        if (trace_positions && player_position(reserve_recipient, p))
            msr_receipt("2P test: %s summoned reserve item %u at %.2fs (spawn %.0f %.0f %.0f, player %.0f %.0f %.0f, facing %.2f %.2f)",
                        player_name(reserve_recipient), item, sched_now_ns() / 1e9,
                        spawn[0], spawn[1], spawn[2], p[0], p[1], p[2], forward[0], forward[2]);
    }
    reserve_recipient = 0;
    reserve_drop_cpu = NULL;
}

u32 msr_coop_reserve_consume(void) {
    if (!reserve_in_course(msr_item_live()) || !reserve_live.second) return 0;
    unsigned next = reserve_live.second;
    reserve_live.second = 0;
    reserve_live.promoted = 1;
    if (trace_positions)
        msr_receipt("2P test: moved reserve item %u into slot one at %.2fs", next, sched_now_ns() / 1e9);
    return next;
}

void msr_coop_reserve_hud_init(u32 hud) {
    reserve_hud.hud = hud;
    reserve_hud.model = 0;
}

void msr_coop_reserve_hud_update(Cpu* cpu, u32 hud) {
    if (!test_enabled() || hud != reserve_hud.hud) return;
    int slot = reserve_save_slot();
    if (slot < 0) return;
    p2_forms_load();
    unsigned item = reserve_in_course(msr_item_live()) ? reserve_live.second : reserve_saved[slot];
    u32 models = rd32(hud + 0x34);
    if (!in_heap(models)) return;
    u32 model = item && item <= RESERVE_TYPES ? rd32(models + 4 * (RESERVE_TYPES + item - 1)) : 0;
    if (model == reserve_hud.model) return;
    if (in_heap(reserve_hud.model))
        reserve_guest_call(cpu, 0x27D248u, reserve_hud.model, 0);
    reserve_hud.model = model;
    if (!in_heap(model)) return;

    // These are native ItemStock models, including when the two slots hold the same item.
    reserve_guest_call(cpu, 0x27EA38u, model, 0);
    reserve_guest_call(cpu, 0x27F23Cu, model, 0x3B213Cu);  // Stock
    u32 pose = rd32(model + 0x14);
    if (!in_heap(pose)) return;
    // Align the different silhouettes with the yellow rim.
    static const float reserve_x[RESERVE_TYPES] = {-45.0f, -45.0f, -51.0f, -51.0f, -38.0f, -56.0f};
    const float position[3] = {reserve_x[item - 1], 72.0f, 34.0f};
    memcpy(g_mem + pose + 4, position, sizeof position);
    const float scale[3] = {0.42f, 0.42f, 0.42f};
    u32 scratch = (cpu->r[13] - 0x20u) & ~7u;
    memcpy(g_mem + scratch, scale, sizeof scale);
    reserve_guest_call(cpu, 0x26E770u, model, scratch);
}

int msr_coop_reserve_refresh(Cpu* cpu, u32 hud) {
    u32 status = msr_item_live();
    if (!reserve_in_course(status) || !reserve_live.promoted) return 0;
    u32 item = rd32(status + RESERVE_ITEM);
    if (!item || item > RESERVE_TYPES) return 0;
    reserve_guest_call(cpu, 0x15897Cu, hud, item);
    return 1;
}

static void recover_lives_on_clear(Cpu* cpu, u32 record) {
    if (!msr_coop_has_players() || deaths_scene != COURSE_ID || !deaths_armed ||
        record != active_save_record() || rd16(record + SAVE_LIVES) != 0) return;
    int one_alive = player_alive(cpu, mario), two_alive = player_alive(cpu, luigi);
    if (one_alive == two_alive) return;
    map_recovery_slot = record_slot(cpu, record);
    map_recovery_player = one_alive ? 1 : 0;
    wr16(record + SAVE_LIVES, RECOVERY_LIVES);
    msr_receipt("2P: %s cleared with no lives left; restored %d lives", player_name(one_alive ? mario : luigi),
                RECOVERY_LIVES);
}

// The native save already tracks each brother's clear separately. Set both switches for a joint
// clear, leaving the normal save, unlocks and score update to run once.
u32 msr_coop_goal_credit(Cpu* cpu, u32 record, u32 course, u32 original_key) {
    if (in_heap(record)) recover_lives_on_clear(cpu, record);
    u32 winner = goal_rider() ? goal.flag_winner : 0;
    if (!winner || !in_heap(record)) return original_key;
    int winner_luigi = actor_is_luigi(winner);
    if (goal.second_controller) {
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        guest.r[0] = record;
        guest.r[1] = course;
        guest.r[2] = winner_luigi ? MARIO_CLEAR_KEY : LUIGI_CLEAR_KEY;
        guest.r[14] = 0;
        msr_call_indirect(&guest, SET_COURSE_FLAG);
    }
    p2_forms_load();
    int slot = record_slot(cpu, record);
    if (slot >= 0 && course < GOAL_COURSES) goal_flag_winner[slot][course] = winner_luigi ? 2 : 1;
    if (trace_positions) msr_receipt("2P test: course %u clear credited to %s", course,
                                     goal.second_controller ? "Mario and Luigi" : player_name(winner));
    return winner_luigi ? LUIGI_CLEAR_KEY : MARIO_CLEAR_KEY;
}

u32 msr_coop_goal_map_flag(Cpu* cpu, u32 course, int gold) {
    if (!test_enabled() || course >= GOAL_COURSES) return 0;
    p2_forms_load();
    int slot = current_slot(cpu);
    if (slot < 0) return 0;
    u8 winner = goal_flag_winner[slot][course];
    if (winner == 1) return gold ? 0x3A21BCu : 0x3A21C8u;
    if (winner == 2) return gold ? 0x3A21D0u : 0x3A21DCu;
    return 0;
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
    if (form < 0) form = (int)guest_call0(cpu, START_FORM_GET);
    u32 data = rd32(luigi + 0x74);
    u32 holder = in_heap(data) ? rd32(data + 0x40) : 0;
    if (form < 0 || form > 6 || !in_heap(holder)) return;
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
enum { MAP_PLAYER_SIZE = 0x40, MAP_PLAYER_INIT = 0x188DA8, MAP_PLAYER_VT = 0x3CDFCC,
       MAP_MODEL_VT = 0x3C6A14, START_ACTION = 0x27F23C };
#define MAP_LEFT 90.0f
#define MAP_AWAY 100000.0f
#define MAP_PIPE_JUMP_FRAME 40.0f  // DemoDokanWorldWarp's jump cue
extern int msr_coop_brother_override;   // 0x277CE4's answer while set (below)
static u32 map_one, map_two;
static unsigned map_scene;
static int map_voice_forms[2];
static int map_busy;
static u32 map_landing_model, map_landing_resume, map_action;
static u64 map_landing_since;
static struct {
    int lead_is_luigi, exiting, jumped, lead_shifted;
    float lead_x, shifted_x;
} map_pipe;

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
    // A course loaded without map preload can also lack a holder for the extra brother.
    if ((!map_busy && !spawning && !demo_loading) || !in_heap(ring)) return holder;
    u32 array = rd32(ring), capacity = rd32(ring + 4), start = rd32(ring + 8), count = rd32(ring + 12);
    if (!in_heap(array) || !count || !capacity || count > capacity) return holder;
    for (u32 k = 0; k < count; k++)
        if (rd32(array + 4 * ((start + k) % capacity)) == holder) return holder;
    u32 last = rd32(array + 4 * ((start + count - 1) % capacity));
    if (!in_heap(last)) return holder;
    static unsigned told;
    if (told != msr_scene_changes) {
        told = msr_scene_changes;
        msr_receipt("2P: player two's %s archives go into the scene's holder %08X (not %08X)",
                    hint_spawn ? "Hint Room" : demo_loading ? "cutscene" : spawning ? "course" : "map", last, holder);
    }
    return last;
}

int msr_coop_map_init(Cpu* cpu, u32 obj) {   // 1: done here
    if (!test_enabled() || map_busy || !in_heap(obj)) return 0;
    u8 fresh[MAP_PLAYER_SIZE];
    memcpy(fresh, g_mem + obj, MAP_PLAYER_SIZE);
    map_guest_call(cpu, MAP_PLAYER_INIT, obj);
    int form = p2_start_form(cpu);
    int lead_form = (int)guest_call0(cpu, START_FORM_GET);
    int lead_is_luigi = guest_call0(cpu, SELECTED_BROTHER_GET) != 0;
    u32 two = map_guest_call(cpu, 0x2932A8u, MAP_PLAYER_SIZE);
    if (!in_heap(two)) return 1;
    memcpy(g_mem + two, fresh, MAP_PLAYER_SIZE);
    msr_coop_brother_override = !lead_is_luigi;
    msr_coop_form_override = form;
    map_guest_call(cpu, MAP_PLAYER_INIT, two);
    msr_coop_brother_override = -1;
    msr_coop_form_override = -1;
    map_one = obj;
    map_two = two;
    map_scene = msr_scene_changes;
    map_voice_forms[0] = lead_form;
    map_voice_forms[1] = form < 0 ? lead_form : form;
    map_landing_model = map_landing_resume = map_action = 0;
    memset(&map_pipe, 0, sizeof map_pipe);
    map_pipe.lead_is_luigi = lead_is_luigi;
    if (map_recovery_slot != current_slot(cpu)) map_recovery_player = -1;
    if (final_world && !entered_course) final_map_ready = sched_now_ns();
    msr_receipt("2P: world map with both brothers (map players %08X %08X, models %08X %08X, power-up %d)",
                obj, two, rd32(obj + 8), rd32(two + 8), form);
    if (trace_positions)
        msr_receipt("2P test: map player one is %s, player two is %s", lead_is_luigi ? "Luigi" : "Mario",
                    lead_is_luigi ? "Mario" : "Luigi");
    return 1;
}

static int map_models(u32* one, u32* two) {
    // The file cache announces a scene change before the map finishes the entry jump.
    if (!map_two || msr_scene_changes - map_scene > 1 ||
        rd32(map_one) != MAP_PLAYER_VT || rd32(map_two) != MAP_PLAYER_VT) return 0;
    *one = rd32(map_one + 8);
    *two = rd32(map_two + 8);
    return in_heap(*one) && in_heap(*two) && rd32(*one) == MAP_MODEL_VT && rd32(*two) == MAP_MODEL_VT &&
           in_heap(rd32(*one + 0x14)) && in_heap(rd32(*two + 0x14));
}

static struct VoiceOwner map_voice_owner(u32 keeper) {
    u32 one, two;
    if (map_models(&one, &two)) {
        if (owns_model_sound(one, keeper)) return (struct VoiceOwner){1, map_voice_forms[0]};
        if (owns_model_sound(two, keeper)) return (struct VoiceOwner){2, map_voice_forms[1]};
    }
    return (struct VoiceOwner){0, -1};
}

// The native loading wipe has separate Mario and Luigi cues and selects either
// the regular or Special World pair. Add the other cue only on that same path.
void msr_coop_wipe_voice(Cpu* cpu, u32 alternate) {
    if (!test_enabled()) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    wr32(guest.r[13], rd32(cpu->r[1]));
    wr32(guest.r[13] + 4, alternate);
    guest.r[1] = guest.r[13];
    msr_call_indirect(&guest, 0x2710B8u);
    if (trace_positions)
        msr_receipt("2P test: loading wipe also requests %s", (const char*)(g_mem + alternate));
}

static u32 map_landing_call(Cpu* cpu, u32 fn, u32 model, u32 action) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = model;
    guest.r[1] = action;
    guest.r[2] = 0;
    map_busy = 1;
    msr_call_indirect(&guest, fn);
    map_busy = 0;
    return guest.r[0];
}

static void map_recovery_landing(Cpu* cpu, u32 one, u32 two) {
    u64 now = sched_now_ns();
    if (map_landing_model) {
        if (now - map_landing_since < REVIVE_ARRIVAL_LIMIT_NS &&
            !map_landing_call(cpu, 0x3307D0u, map_landing_model, 0)) return;
        if (map_landing_resume) map_landing_call(cpu, START_ACTION, map_landing_model, map_landing_resume);
        map_landing_model = 0;
        return;
    }
    if (map_recovery_player < 0 || g_mem[one + 0x59]) return;
    // The map's landing begins with the first visible frame of the brothers' models.
    u32 model = map_recovery_player ? two : one;
    int player = map_recovery_player;
    map_recovery_player = map_recovery_slot = -1;
    // Start the exact skeletal track used by the in-course P-Wing revival.
    if (!map_landing_call(cpu, 0x24FD44u, model, PWING_LAND_ACTION)) return;
    map_landing_model = model;
    map_landing_since = now;
    map_landing_resume = map_action ? map_action : 0x3B169Cu;   // Wait
    msr_receipt("2P: player %d starts the P-Wing revival landing on the world map at %.2fs", player + 1, now / 1e9);
}

static float map_action_frame(Cpu* cpu, u32 model) {
    u32 tracks = rd32(model + 0x28);
    if (!in_heap(tracks) || !in_heap(rd32(tracks))) return 0.0f;
    u32 animator = rd32(rd32(tracks) + 0x20);
    if (!in_heap(animator)) return 0.0f;
    u32 animation = map_landing_call(cpu, 0x24E384u, animator, 0);
    if (!in_heap(animation)) return 0.0f;
    float frame;
    memcpy(&frame, g_mem + animation + 0x38, sizeof frame);
    return frame;
}

void msr_coop_model_control(Cpu* cpu, u32 model) {   // 0x133E60
    u32 one, two;
    if (map_busy || !map_models(&one, &two) || model != one) return;
    voice_frame(cpu);
    map_recovery_landing(cpu, one, two);
    u32 a = rd32(one + 0x14), b = rd32(two + 0x14);
    float p[6];   // the position, then the rotation in degrees
    memcpy(p, g_mem + a + 4, sizeof p);
    if (map_pipe.lead_shifted) {
        // Native map control can write a fresh position between model updates.
        if (p[0] == map_pipe.shifted_x) {
            p[0] = map_pipe.lead_x;
            memcpy(g_mem + a + 4, p, sizeof p[0]);
        }
        map_pipe.lead_shifted = 0;
    }
    if (!map_pipe.exiting) {
        p[0] -= MAP_LEFT;
    } else {
        if (!map_pipe.jumped && map_action_frame(cpu, one) >= MAP_PIPE_JUMP_FRAME) {
            map_pipe.jumped = 1;
            if (trace_positions) msr_receipt("2P test: Luigi moves beside the world warp pipe at %.2fs",
                                             sched_now_ns() / 1e9);
        }
        if (map_pipe.jumped && map_pipe.lead_is_luigi) {
            map_pipe.lead_x = p[0];
            map_pipe.shifted_x = p[0] - MAP_LEFT;
            map_pipe.lead_shifted = 1;
            memcpy(g_mem + a + 4, &map_pipe.shifted_x, sizeof map_pipe.shifted_x);
        } else if (map_pipe.jumped) {
            p[0] -= MAP_LEFT;
        }
    }
    if (g_mem[one + 0x59]) p[1] -= MAP_AWAY;   // player one not shown yet (until his entrance)
    memcpy(g_mem + b + 4, p, sizeof p);
}

// CourseSelectPlayer sets the run track's speed on the lead model each step,
// after starting RunCourseSelect. Give the second model the same native rate.
void msr_coop_map_run_rate(Cpu* cpu) {
    u32 one, two;
    if (!map_models(&one, &two) || cpu->r[0] != one) return;
    void F_00243934(Cpu*);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    guest.r[0] = two;
    F_00243934(&guest);
}

int msr_coop_start_action(Cpu* cpu, u32 actor, u32 name) {   // 0x27F23C
    u32 one, two;
    if (map_busy || !map_models(&one, &two) || actor != one) return 0;
    const char* action = name >= 0x100000u && name < 0x17fffe00u ? (const char*)(g_mem + name) : "?";
    if (strcmp(action, "DemoDokanWorldWarp") == 0) {
        map_pipe.exiting = 1;
        map_pipe.jumped = 0;
    } else if (map_pipe.exiting && strcmp(action, "Wait") != 0) {
        map_pipe.exiting = 0;
    }
    map_action = name;
    if (map_landing_model) map_landing_resume = name;
    if (map_landing_model != two) map_landing_call(cpu, START_ACTION, two, name);
    if (trace_positions) msr_receipt("2P test: map action \"%.32s\" at %.2fs", action, sched_now_ns() / 1e9);
    return map_landing_model == one;
}

// Special 1's castle uses the native replay branches for the prison intro,
// captive NPCs and goal pose while keeping the Special World course layout.
static unsigned prison_scene = ~0u;

u32 msr_coop_prison_intro(u32 cleared) {
    if (!test_enabled()) return cleared;
    prison_scene = msr_scene_changes;
    if (trace_positions) msr_receipt("2P test: skipped the Luigi prison intro");
    return 1;
}

u32 msr_coop_prison_luigi(u32 cleared) {
    // The LuigiNpc actors exist only in the Special 1 castle. The native
    // replay path also releases their camera switch when it removes them.
    return cleared || test_enabled();
}

u32 msr_coop_prison_goal(u32 cleared) {
    return cleared || (test_enabled() && prison_scene == msr_scene_changes);
}

int msr_coop_rescue_outro(void) {
    if (!test_enabled()) return 0;
    if (trace_positions) msr_receipt("2P test: skipped the Luigi rescue outro");
    return 1;
}

// Co-op is still selected when the ending runs without the course players.
u32 msr_coop_skip_luigi_letter(u32 native_skip) {
    if (!test_enabled()) return native_skip;
    if (!native_skip && trace_positions) msr_receipt("2P test: skipped the post-credits Luigi letter");
    return 1;
}

// Cutscenes. The story, castle and airship scenes use a player model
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
// framing both players pulled the airship intro's camera into the ground. The Game Over demo
// also has its own pair, since it can coexist with a course intro. Story scenes cast Mario
// in the original role and put Luigi on the same authored path with a trailing offset.
enum { DEMO_PLAYER_VT = 0x3CA050, DEMO_PLAYER_SIZE = 0x94, DEMO_INIT = 0x15A9D0, GAME_NEW = 0x2932A8,
       TANOOKI_FORM = 3, GAME_ANIMATIONS = 0x3B95A4, TANOOKI_FLIGHT = 0x1B8ED4,
       GAME_SPRINT = 0x3C2434, CREDITS_JUMP_FRAME = 175, IDENTITY_PLACEMENT = 0x430A88 };
#define DEMO_BESIDE 85.0f
#define DEMO_BEHIND 130.0f
#define GAME_OVER_BESIDE 120.0f
int msr_coop_brother_override = -1;
enum DemoKind {
    DEMO_OTHER, DEMO_CASTLE, DEMO_AIRSHIP, DEMO_CREDITS, DEMO_OPENING,
    DEMO_WORLD_LETTER, DEMO_SPECIAL_UNLOCK, DEMO_KOOPA_LAST
};
static enum DemoKind demo_kind;
static int demo_busy;
enum { OPENING_LETTER_HOLD = 515, OPENING_LETTER_LAND = 534 };
static struct {
    unsigned frame;
    int holding;
} letter_wait;
enum { CREDITS_TAKEOFF, CREDITS_STEER, CREDITS_DEPART, CREDITS_OFFSCREEN };
static struct {
    u32 player;
    int phase, facing, sprinting;
    u32 run_root;
    float offset[2], speed[2];
} credits_flight;
#define INTRO_MAX_NS 30000000000ull
#define KOOPA_LAST_INTRO_MAX_NS 40000000000ull
static u32 demo_active;
static unsigned demo_active_scene;
static u64 demo_active_since;

static void demo_hold_camera(u32 player) {
    demo_active = player;
    demo_active_scene = msr_scene_changes;
    demo_active_since = sched_now_ns();
}

static int demo_playing(void) {
    u64 max_time = demo_kind == DEMO_KOOPA_LAST ? KOOPA_LAST_INTRO_MAX_NS : INTRO_MAX_NS;
    return demo_active && demo_active_scene == msr_scene_changes && sched_now_ns() - demo_active_since < max_time;
}

static int airship_course(void) {
    return demo_kind == DEMO_AIRSHIP && demo_scene == msr_scene_changes;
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

static int demo_has_action(u32 dp, unsigned index, const char* name) {
    u32 list = rd32(dp + 4);
    if (!in_heap(list) || (int)rd32(dp + 8) <= (int)index) return 0;
    u32 text = rd32(list + index * 4);
    if (text < 0x100000u || text > 0x17fffe00u) return 0;
    return !strncmp((const char*)(g_mem + text), name, strlen(name));
}

static int demo_first_action(u32 dp, const char* name) {
    return demo_has_action(dp, 0, name);
}

static enum DemoKind demo_story_kind(u32 dp) {
    if (demo_has_action(dp, 1, "DemoOpeningB")) return DEMO_OPENING;
    if (demo_first_action(dp, "DemoWorldIntervalIn")) return DEMO_WORLD_LETTER;
    if (demo_first_action(dp, "DemoWorldIntervalSpecial")) return DEMO_SPECIAL_UNLOCK;
    return DEMO_OTHER;
}

static int demo_is_story(enum DemoKind kind) {
    return kind == DEMO_OPENING || kind == DEMO_WORLD_LETTER || kind == DEMO_SPECIAL_UNLOCK;
}

static unsigned world_letter_wait_frame(u32 dp) {
    // Stop at a grounded pose before the first leap for the letter in each incoming clip.
    if (demo_first_action(dp, "DemoWorldIntervalInFunny")) return 130;
    if (demo_first_action(dp, "DemoWorldIntervalInTail")) return 232;
    if (demo_first_action(dp, "DemoWorldIntervalInSearch")) return 268;
    return 140;  // In and InAngry share the same letter jump.
}

u32 msr_coop_credits_animation_table(u32 dp, u32 table) {
    if (demo_scene == msr_scene_changes && dp == credits_flight.player) return GAME_ANIMATIONS;
    if (test_enabled() && msr_coop_brother_override < 0) {
        if (demo_first_action(dp, "DemoEndRollA")) {
            demo_loading = 1;
            msr_coop_brother_override = 0;  // Mario carries Peach in the co-op credits.
        } else if (demo_story_kind(dp)) {
            demo_loading = 1;
            msr_coop_brother_override = 0;
        }
    }
    return table;
}

int msr_coop_demo_init(Cpu* cpu, u32 dp) {   // 1: done here
    if (!test_enabled() || demo_busy || rd32(dp) != DEMO_PLAYER_VT) return 0;
    u8 fresh[DEMO_PLAYER_SIZE];
    memcpy(fresh, g_mem + dp, DEMO_PLAYER_SIZE);
    int previous_brother = msr_coop_brother_override;
    demo_guest_call(cpu, DEMO_INIT, dp, 0, 0);
    demo_loading = 0;
    msr_coop_brother_override = previous_brother;
    int final_boss = !final_castle_loading && demo_first_action(dp, "DemoKoopaLast");
    if (demo_first_action(dp, "DemoCourseStart")) demo_hold_camera(dp);
    if (trace_positions) {
        u32 list = rd32(dp + 4), text = in_heap(list) ? rd32(list) : 0;
        msr_receipt("2P test: demo player %08X (%.40s) at %.2fs", dp, text >= 0x100000u && text < 0x17fffe00u ? (const char*)(g_mem + text) : "-", sched_now_ns() / 1e9);
    }
    enum DemoKind kind = demo_story_kind(dp);
    if (kind == DEMO_OTHER) {
        kind = final_boss ? DEMO_KOOPA_LAST :
               demo_first_action(dp, "DemoEndRollA") ? DEMO_CREDITS :
               demo_first_action(dp, "DemoCourseStartShip") ? DEMO_AIRSHIP :
               demo_first_action(dp, "DemoCourseStartFortress") || demo_first_action(dp, "DemoCourseStartCastleBig")
                   ? DEMO_CASTLE : DEMO_OTHER;
    }
    int game_over = demo_first_action(dp, "DemoGameOver");
    if (!kind && !game_over) return 1;
    u32 two = demo_guest_call(cpu, GAME_NEW, DEMO_PLAYER_SIZE, 0, 0);
    if (!in_heap(two)) return 1;
    memcpy(g_mem + two, fresh, DEMO_PLAYER_SIZE);
    int story = demo_is_story(kind);
    int form = game_over || kind == DEMO_CREDITS || story ? -1 : p2_start_form(cpu);
    if (form >= 0) wr32(two + 0x80, (u32)form);   // the constructor's r1 (0x15ADEC), from 0x25B784
    demo_loading = story || kind == DEMO_CREDITS || final_boss;
    msr_coop_brother_override = story || kind == DEMO_CREDITS || !guest_call0(cpu, SELECTED_BROTHER_GET);
    demo_guest_call(cpu, DEMO_INIT, two, 0, 0);
    msr_coop_brother_override = -1;
    if (game_over) {
        game_over_one = dp;
        game_over_two = two;
        game_over_scene = msr_scene_changes;
    } else {
        demo_kind = kind;
        demo_scene = msr_scene_changes;
        demo_one = dp;
        demo_two = two;
        demo_story_cast = story;
        letter_wait.frame = kind == DEMO_WORLD_LETTER ? world_letter_wait_frame(dp) :
                            kind == DEMO_OPENING ? OPENING_LETTER_HOLD : 0;
        letter_wait.holding = 0;
        if (kind != DEMO_CREDITS) voice_frame(cpu);
    }
    if (kind == DEMO_CREDITS) {
        // Use the regular action bank for Luigi's sprint and steerable glide.
        memset(&credits_flight, 0, sizeof credits_flight);
        u32 fly = demo_guest_call(cpu, GAME_NEW, DEMO_PLAYER_SIZE, 0, 0);
        if (in_heap(fly)) {
            credits_flight.player = fly;
            memcpy(g_mem + fly, fresh, DEMO_PLAYER_SIZE);
            wr32(fly + 0x80, 0);  // The run starts in normal form.
            msr_coop_brother_override = 1;
            demo_guest_call(cpu, DEMO_INIT, fly, 0, 0);
            msr_coop_brother_override = -1;
            demo_guest_call(cpu, 0x27AE7Cu, demo_model(fly), 0, 0);
        }
    }
    demo_loading = 0;
    msr_receipt("2P: %s with both brothers (demo players %08X %08X, models %08X %08X)",
                game_over ? "Game Over demo" : kind == DEMO_CREDITS ? "credits" :
                kind == DEMO_AIRSHIP ? "airship intro" : kind == DEMO_CASTLE ? "castle intro" :
                kind == DEMO_OPENING ? "new-save opening" : kind == DEMO_WORLD_LETTER ? "world unlock" :
                final_boss ? "final Bowser intro" : "Special Worlds unlock",
                dp, two, rd32(dp + 0x3C), rd32(two + 0x3C));
    return 1;
}

static void credits_follower_offset(float matrix[12]) {
    for (int row = 0; row < 12; row += 4)
        matrix[row + 3] -= 120.0f * matrix[row] + 180.0f * matrix[row + 2];
    matrix[7] += 35.0f;
}

static int credits_current(void) {
    return demo_kind == DEMO_CREDITS && demo_scene == msr_scene_changes;
}

int msr_coop_credits_steering(void) {
    return credits_current() && credits_flight.phase == CREDITS_STEER;
}

static void credits_change_form(Cpu* cpu, u32 player, u32 form) {
    // The native cast wrapper reads its DemoPlayer from the slot at +0x34.
    u32 cast_for_luigi = (cpu->r[13] - 0x40u) & ~7u;
    wr32(cast_for_luigi + 0x34, player);
    demo_guest_call(cpu, 0x2708A8u, cast_for_luigi, form, 1);
}

void msr_coop_credits_transform(Cpu* cpu, u32 cast, u32 form) {
    if (!credits_current() || rd32(cast + 0x34) != demo_one) return;
    credits_change_form(cpu, demo_two, form);
    if (trace_positions)
        msr_receipt("2P test: brothers take Tanooki form together at %.2fs", sched_now_ns() / 1e9);
}

void msr_coop_credits_sprint(Cpu* cpu, u32 stage) {
    if (!credits_current() || credits_flight.phase != CREDITS_TAKEOFF || !credits_flight.player) return;
    u32 cast = rd32(stage + 8);
    if (!in_heap(cast) || rd32(cast + 0x34) != demo_one) return;
    u32 nerve = demo_guest_call(cpu, rd32(rd32(stage)), stage, 0, 0);
    if (!in_heap(nerve)) return;
    u32 step = rd32(nerve + 0xC);
    u32 runner = demo_model(credits_flight.player);
    if (!in_heap(runner)) return;
    if (step >= CREDITS_JUMP_FRAME) {
        if (credits_flight.sprinting) {
            demo_guest_call(cpu, 0x27AE7Cu, runner, 0, 0);
            demo_guest_call(cpu, 0x26A9F4u, demo_model(demo_two), 0, 0);
            credits_flight.sprinting = 0;
            if (trace_positions)
                msr_receipt("2P test: Luigi switches from his sprint to the credits jump at %.2fs", sched_now_ns() / 1e9);
        }
        return;
    }
    if (!step) return;
    if (!credits_flight.sprinting) {
        // Follow the authored root path while the regular Dash clip animates Luigi's body.
        u32 root_name = (cpu->r[13] - 0x40u) & ~7u;
        memcpy(g_mem + root_name, "AllRoot", sizeof "AllRoot");
        credits_flight.run_root = demo_guest_call(cpu, 0x2519A0u, demo_model(demo_one), root_name, 1);
        if (!in_heap(credits_flight.run_root)) return;
        demo_guest_call(cpu, 0x27AE7Cu, demo_model(demo_two), 0, 0);
        demo_guest_call(cpu, 0x26A9F4u, runner, 0, 0);
        demo_guest_call(cpu, 0x27F23Cu, runner, GAME_SPRINT, 1);
        credits_flight.sprinting = 1;
        if (trace_positions)
            msr_receipt("2P test: Luigi starts his regular sprint at %.2fs", sched_now_ns() / 1e9);
    }
    float matrix[12], placement[12];
    memcpy(matrix, g_mem + credits_flight.run_root, sizeof matrix);
    memcpy(placement, g_mem + demo_one + 0xC, sizeof placement);
    for (int row = 0; row < 12; row += 4)
        matrix[row + 3] -= 120.0f * placement[row] + 180.0f * placement[row + 2];
    memcpy(g_mem + credits_flight.player + 0xC, matrix, sizeof matrix);
    demo_guest_call(cpu, 0x15AD34u, credits_flight.player, IDENTITY_PLACEMENT, 1);
}

static int credits_follower_action(Cpu* cpu, u32 action) {
    if (!in_heap(credits_flight.player)) return 0;
    u32 model = demo_model(credits_flight.player);
    if (!in_heap(model)) return 0;
    if (action == 1 && credits_flight.phase == CREDITS_TAKEOFF) {
        demo_guest_call(cpu, 0x27AE7Cu, demo_model(demo_two), 0, 0);
        credits_change_form(cpu, credits_flight.player, TANOOKI_FORM);
        model = demo_model(credits_flight.player);
        demo_guest_call(cpu, 0x26A9F4u, model, 0, 0);
        demo_guest_call(cpu, 0x27F23Cu, model, TANOOKI_FLIGHT, 1);
        credits_flight.phase = CREDITS_STEER;
        credits_flight.facing = -1;
        if (trace_positions)
            msr_receipt("2P test: Luigi starts the Tanooki credits flight at %.2fs", sched_now_ns() / 1e9);
    }
    if (action == 2 && credits_flight.phase != CREDITS_TAKEOFF && credits_flight.phase != CREDITS_OFFSCREEN) {
        demo_guest_call(cpu, 0x27AE7Cu, model, 0, 0);
        credits_flight.phase = CREDITS_OFFSCREEN;
        if (trace_positions)
            msr_receipt("2P test: Luigi leaves the credits shot at x=%+.1f, %.2fs",
                        credits_flight.offset[0], sched_now_ns() / 1e9);
    }
    return credits_flight.phase != CREDITS_TAKEOFF;
}

void msr_coop_credits_depart(u32 flight) {
    if (!msr_coop_credits_steering() || rd32(flight + 8) != demo_model(demo_one)) return;
    credits_flight.phase = CREDITS_DEPART;
    credits_flight.facing = 1;
    if (trace_positions)
        msr_receipt("2P test: Luigi starts his rightward credits exit at x=%+.1f, %.2fs",
                    credits_flight.offset[0], sched_now_ns() / 1e9);
}

void msr_coop_credits_frame(Cpu* cpu, u32 flight) {
    if (!credits_current() || rd32(flight + 8) != demo_model(demo_one)) return;
    if (credits_flight.phase == CREDITS_STEER) {
        const s16 stick[2] = {msr_luigi_circle_x, msr_luigi_circle_y};
        const float min[2] = {-630.0f, -230.0f}, max[2] = {370.0f, 210.0f};
        for (int axis = 0; axis < 2; axis++) {
            float input = abs(stick[axis]) > 23 ? stick[axis] / 156.0f : 0.0f;
            float old = credits_flight.offset[axis];
            credits_flight.speed[axis] += 0.18f * (16.0f * input - credits_flight.speed[axis]);
            credits_flight.offset[axis] = fminf(max[axis], fmaxf(min[axis], old + credits_flight.speed[axis]));
            float movement = credits_flight.offset[axis] - old;
            if (axis == 0 && fabsf(movement) > 0.05f)
                credits_flight.facing = movement > 0.0f ? 1 : -1;
            if (credits_flight.offset[axis] == min[axis] || credits_flight.offset[axis] == max[axis])
                credits_flight.speed[axis] = movement;
        }
    } else if (credits_flight.phase == CREDITS_DEPART) {
        // The native credits controller gives this shot 60 frames to finish.
        credits_flight.offset[0] += 46.0f;
        credits_flight.offset[1] += 1.0f;
    } else {
        return;
    }
    float anchor[3], matrix[12];
    // Use the flight controller's unsteered placement as the shared flight path.
    memcpy(anchor, g_mem + flight + 0x10, sizeof anchor);
    memcpy(matrix, g_mem + demo_one + 0xC, sizeof matrix);
    for (int axis = 0; axis < 3; axis++) {
        int row = axis * 4;
        matrix[row + 3] = anchor[axis] + (credits_flight.offset[0] - 120.0f) * matrix[row]
                         + (credits_flight.offset[1] + 35.0f) * matrix[row + 1] - 180.0f * matrix[row + 2];
        float right = matrix[row];
        matrix[row] = -credits_flight.facing * matrix[row + 2];
        matrix[row + 2] = credits_flight.facing * right;
    }
    memcpy(g_mem + credits_flight.player + 0xC, matrix, sizeof matrix);
    demo_guest_call(cpu, 0x15AD34u, credits_flight.player, IDENTITY_PLACEMENT, 1);
}

static void demo_animation_rate(Cpu* cpu, u32 model, float rate) {
    void F_00243934(Cpu*);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = model;
    guest.r[1] = 0;  // the primary skeletal track
    guest.r[14] = 0;
    memcpy(&guest.vfp.s[0], &rate, sizeof rate);
    F_00243934(&guest);
}

void msr_coop_letter_frame(Cpu* cpu, u32 stage) {
    int opening = demo_kind == DEMO_OPENING;
    if ((!opening && demo_kind != DEMO_WORLD_LETTER) || demo_scene != msr_scene_changes ||
        !letter_wait.frame || (!opening && letter_wait.holding)) return;
    u32 cast = rd32(stage + 8);
    if (!in_heap(cast) || rd32(cast + 0x34) != demo_one) return;
    u32 lead = demo_model(demo_one), follower = demo_model(demo_two);
    if (!in_heap(lead) || !in_heap(follower)) return;

    void F_0024BA40(Cpu*);
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = lead;
    guest.r[14] = 0;
    F_0024BA40(&guest);
    float frame;
    memcpy(&frame, &guest.vfp.s[0], sizeof frame);
    if (opening && frame >= OPENING_LETTER_LAND) {
        if (letter_wait.holding) {
            // Skip the airborne frames and rejoin Mario at the landing pose.
            void F_0024AC64(Cpu*);
            guest = *cpu;
            guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
            guest.r[0] = follower;
            guest.r[1] = 0;
            guest.r[14] = 0;
            memcpy(&guest.vfp.s[0], &frame, sizeof frame);
            F_0024AC64(&guest);
            demo_animation_rate(cpu, follower, 1.0f);
            letter_wait.holding = 0;
            if (trace_positions)
                msr_receipt("2P test: Luigi resumes the opening after the letter jump at frame %.0f, %.2fs",
                            frame, sched_now_ns() / 1e9);
        }
        letter_wait.frame = 0;
        return;
    }
    if (letter_wait.holding || !(frame >= letter_wait.frame)) return;

    demo_animation_rate(cpu, follower, 0.0f);
    letter_wait.holding = 1;
    if (trace_positions) msr_receipt("2P test: Luigi waits for Mario's letter at frame %.0f, %.2fs",
                                     frame, sched_now_ns() / 1e9);
}

void msr_coop_demo_call(Cpu* cpu, u32 dp, u32 fn) {
    if (demo_busy) return;
    if (dp == demo_active && fn == 0x15AD00u) {
        demo_active = 0;
        if (trace_positions) msr_receipt("2P test: demo player %08X appears at %.2fs", dp, sched_now_ns() / 1e9);
    }
    int game_over = game_over_two && dp == game_over_one && game_over_scene == msr_scene_changes;
    u32 two = game_over ? game_over_two : demo_two;
    if ((!game_over && (dp != demo_one || demo_scene != msr_scene_changes)) ||
        !two || rd32(two) != DEMO_PLAYER_VT) return;
    if (!game_over && demo_kind == DEMO_KOOPA_LAST && fn == 0x15A86Cu && cpu->r[1] == 0)
        demo_hold_camera(dp);
    int credits = !game_over && demo_kind == DEMO_CREDITS;
    if (credits && fn == 0x15A86Cu && credits_follower_action(cpu, cpu->r[1])) return;
    if (fn == 0x15AD34u) {
        if (credits && credits_flight.phase != CREDITS_TAKEOFF) return;
        float m[12];
        memcpy(m, g_mem + dp + 0xC, sizeof m);
        if (credits) {
            credits_follower_offset(m);
        } else if (game_over || demo_kind == DEMO_CASTLE || demo_kind == DEMO_KOOPA_LAST) {
            // Stand beside the first player, along the placement's x axis.
            float beside = game_over ? GAME_OVER_BESIDE : DEMO_BESIDE;
            m[3] += m[0] * beside; m[7] += m[4] * beside; m[11] += m[8] * beside;
        } else if (demo_is_story(demo_kind)) {
            for (int row = 0; row < 12; row += 4)
                m[row + 3] -= 125.0f * m[row] + 100.0f * m[row + 2];
            if (demo_kind == DEMO_SPECIAL_UNLOCK) m[7] += 180.0f;  // trail above Mario down the pipe
        } else {                       // behind: back along his z axis (the way he faces)
            m[3] -= m[2] * DEMO_BEHIND; m[7] -= m[6] * DEMO_BEHIND; m[11] -= m[10] * DEMO_BEHIND;
        }
        memcpy(g_mem + two + 0xC, m, sizeof m);
    }
    demo_guest_call(cpu, fn, two, 0, 0);
    // Dismissing a world letter, or skipping the opening's jump, starts a new action.
    if (!game_over && letter_wait.holding && fn == 0x15A86Cu &&
        ((demo_kind == DEMO_WORLD_LETTER && cpu->r[1] == 1) ||
         (demo_kind == DEMO_OPENING && cpu->r[1] != 1))) {
        u32 model = demo_model(two);
        if (in_heap(model)) demo_animation_rate(cpu, model, 1.0f);
        letter_wait.holding = 0;
        if (trace_positions) msr_receipt("2P test: Luigi follows Mario after the letter at %.2fs", sched_now_ns() / 1e9);
    }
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
static struct { u32 component, controller; } note_slots[NOTE_SLOTS];
static unsigned note_scene;
static u32 note_previous;

#ifdef __SWITCH__
u32 msr_coop_switch_note_jump(u32 component, u32 fallback) {
    if (!msr_coop_has_players() || rd32(component + NOTE_SLOT) != rd32(luigi + PLAYER_CONTROLLER))
        return fallback;
    return (second_pad_pressed & 3u) != 0;
}
#endif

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

// Rainbow blocks switch from the ordinary bounce component to their own
// cinematic controller. Keep a separate slot until the native release.
enum { RAINBOW_COMPONENT = 0x88 };
static struct {
    unsigned course;
    u32 block, initiator, partner_controller;
    int returning;
} rainbow;

static int rainbow_active(void) {
    return rainbow.block && rainbow.course == COURSE_ID && msr_coop_has_players();
}

int msr_coop_rainbow_busy(u32 block, u32 message, u32 sender) {
    u32 actor = tree_contact_player(sender);
    if (!actor || !rainbow_active() || block != rainbow.block) return 0;
    return message == 0x38 || (actor != rainbow.initiator && (message == 0x3A || message == 0x3B));
}

void msr_coop_rainbow_bind(Cpu* cpu, u32 block, u32 controller, u32 receiver, int launch) {
    u32 initiator = mystery_rider(controller);
    if (!initiator) return;
    rainbow.course = COURSE_ID;
    rainbow.block = block;
    rainbow.initiator = initiator;
    rainbow.partner_controller = 0;
    rainbow.returning = !launch;

    u32 partner = other_player(initiator);
    float position[3];
    if (player_alive(cpu, partner) && player_position(initiator, position))
        rainbow.partner_controller = launch ? portal_bind_player(cpu, partner, receiver)
                                            : rd32(partner + PLAYER_CLIMB_CONTROLLER);
    u32 second = rainbow.partner_controller;
    if (!second) {
        if (rainbow.returning) rainbow.block = 0;
        return;
    }

    if (launch) {
        // The ordinary bounce slot may still hold a controller for this block.
        u32 bounce = rd32(block + RAINBOW_COMPONENT);
        wr32(bounce + NOTE_SLOT, 0);
        u32* previous = note_second(bounce, 0);
        if (previous) *previous = 0;
        position[0] += partner == luigi ? 90.0f : -90.0f;
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        place_bound_player(&guest, second, position);
    }
    if (trace_positions)
        msr_receipt("2P test: %s took both players %s the bonus room",
                    player_name(initiator), launch ? "into" : "out of");
}

u32 msr_coop_rainbow_subject(u32 block, u32 fallback) {
    return rainbow_active() && block == rainbow.block ? rainbow.initiator : fallback;
}

void msr_coop_rainbow_mirror(Cpu* cpu, u32 block, u32 address) {
    if (!rainbow_active() || block != rainbow.block || !rainbow.partner_controller) return;
    u32 controller = rainbow.partner_controller;
    if (rainbow.returning && address != 0x2698A4u) return;
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[0] = controller;
    guest.r[14] = 0;
    if (address == 0x273000u) {
        rainbow.partner_controller = 0;
        mystery_release(&guest, controller, cpu->r[1]);
    } else if (address == 0x2698A4u) {
        float position[3];
        for (unsigned axis = 0; axis < 3; axis++) {
            u32 word = rd32(cpu->r[1] + 4u * axis);
            memcpy(&position[axis], &word, sizeof word);
        }
        u32 partner = mystery_rider(controller);
        position[0] += partner == luigi ? 90.0f : -90.0f;
        if (rainbow.returning && partner && rd32(partner + PLAYER_BOUND_SENSOR)) {
            guest.r[0] = partner;
            msr_call_indirect(&guest, rd32(PLAYER_VTABLE + 0x6Cu));
        }
        place_bound_player(&guest, controller, position);
        if (rainbow.returning) {
            // The return warp only needs to move the partner. Let their usual
            // movement take over and fall from the arrival point immediately.
            if (partner) {
                clear_player_velocity(&guest, partner);
                u32 wait = player_wait_state(partner);
                if (wait) set_player_state(partner, wait + 0xCu);
            }
            rainbow.block = 0;
        }
        if (trace_positions)
            msr_receipt("2P test: both rainbow riders moved to %.0f, %.0f, %.0f",
                        position[0], position[1], position[2]);
    } else {
        msr_call_indirect(&guest, address);
    }
}

void msr_coop_rainbow_finish(u32 block) {
    if (rainbow_active() && rainbow.block == block) rainbow.block = 0;
}

// A trampoline can have two riders through one compression. Keep one extra
// controller and run the native launch once for each rider's collision and heading.
enum { TRAMPOLINE_CONTROLLER = 0x64, TRAMPOLINE_HIGH = 0x7C };

int msr_coop_trampoline_bind(u32 block, u32 controller) {
    u32 actor = mystery_rider(controller);
    if (!actor) return 0;
    u32 first = rd32(block + TRAMPOLINE_CONTROLLER);
    u32* second = note_second(block, player_controller(first) && first != controller);
    if (first == controller || (second && *second == controller)) return 1;
    if (!second) return 0;
    *second = controller;
    if (trace_positions)
        msr_receipt("2P test: %s joined the bounce mushroom %08X",
                    player_name(actor), block);
    return 1;
}

void msr_coop_trampoline_jump(u32 block, u32 native_high) {
#ifdef __SWITCH__
    if (mystery_rider(rd32(block + TRAMPOLINE_CONTROLLER)) == luigi) {
        if (second_pad_held & 3u) native_high = 7;
        else if (native_high > 2u) native_high = 0;
    }
#endif
    wr32(block + TRAMPOLINE_HIGH, native_high);
    if (trace_positions) {
        u32 actor = mystery_rider(rd32(block + TRAMPOLINE_CONTROLLER));
        if (actor) msr_receipt("2P test: bounce mushroom launched %s at %.2fs",
                               player_name(actor), sched_now_ns() / 1e9);
    }
}

int msr_coop_trampoline_next(u32 block) {
    if (!msr_coop_has_players()) return 0;
    u32* second = note_second(block, 0);
    if (!second || !*second) return 0;
    u32 controller = *second;
    *second = 0;
    if (!player_alive(NULL, mystery_rider(controller))) return 0;
    wr32(block + TRAMPOLINE_CONTROLLER, controller);
    return 1;
}

enum { KOOPA_SWITCH_CONTROLLER = 0x64 };
static u32 koopa_switch;
static unsigned koopa_switch_course;

int msr_coop_koopa_switch_busy(u32 object, u32 message, u32 sender) {
    u32 actor = tree_contact_player(sender);
    if (!actor) return 0;
    u32 rider = mystery_rider(rd32(object + KOOPA_SWITCH_CONTROLLER));
    return rider && (message == 0x38 || (message == 0x3A && actor != rider));
}

void msr_coop_koopa_switch_bound(u32 object, u32 controller) {
    u32 actor = mystery_rider(controller);
    if (!actor) return;
    koopa_switch = object;
    koopa_switch_course = COURSE_ID;
    if (trace_positions)
        msr_receipt("2P test: %s pressed Bowser's switch at %.2fs",
                    player_name(actor), sched_now_ns() / 1e9);
}

u32 msr_coop_koopa_camera_subject(u32 fallback) {
    if (!msr_coop_has_players() || !koopa_switch || koopa_switch_course != COURSE_ID) return fallback;
    u32 rider = mystery_rider(rd32(koopa_switch + KOOPA_SWITCH_CONTROLLER));
    return rider ? rider : fallback;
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
    static const char* const names[] = {"note block", "pipe", "warp box"};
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

void msr_coop_spawn_position(Cpu* cpu, u32 pos, u32 actor, u32 spawn) {
    if (final_world == WORLD_8_FINAL_COURSE_LIST && rd32(actor) == PLAYER_VTABLE) {
        float start[3];
        memcpy(start, g_mem + pos, sizeof start);
        if (start[0] == 4050.0f && start[2] == 925.0f) {
            // Relocate the finale's last native spawn to the goal platform beyond Bowser.
            const float platform[3] = {6450.0f, 17570.0f, 1780.0f};
            memcpy(g_mem + pos, platform, sizeof platform);
        }
    }
    if (!spawning) return;
    u32 status = msr_item_live();
    u32 name = status ? rd32(status + 0x20) : 0;  // the stage selected by the Mystery Box course setup
    if (name >= 0x100000u && name < 0x17fffe00u && !strncmp((const char*)(g_mem + name), "MysteryBox", 10)) {
        if (rd32(actor) != PLAYER_VTABLE) return;
        // Use the authored yaw. The player's movement direction is still at
        // its default at this point in the entrance.
        void F_00276AA8(Cpu*);
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        memset(g_mem + guest.r[13], 0, 3 * sizeof(float));
        guest.r[0] = guest.r[13];
        guest.r[1] = spawn;
        guest.r[14] = 0;
        F_00276AA8(&guest);
        float yaw;
        memcpy(&yaw, g_mem + guest.r[13] + 4, sizeof yaw);
        yaw *= 0.01745329252f;
        offset_float(pos, 100.0f * sinf(yaw));
        offset_float(pos + 8, 100.0f * cosf(yaw));
        if (trace_positions) {
            float p[3];
            memcpy(p, g_mem + pos, sizeof p);
            msr_receipt("2P test: Mystery Box player two spawns at %.0f %.0f %.0f", p[0], p[1], p[2]);
        }
        return;
    }
    offset_float(pos, 145.0f);
    offset_float(pos + 8, 100.0f);
}

// The spawn selector has read StartInfo 99's position and still has its BYML reference.
// Match the intended stage's coordinates before using its late-course spawn entry.
void msr_coop_final_start_info(u32 sp) {
    if (!final_world) return;
    float pos[3];
    memcpy(pos, g_mem + sp + 0x18, sizeof pos);
    int castle = final_world == WORLD_8_FINAL_COURSE_LIST && pos[0] == 4050.0f && pos[2] == 925.0f;
    int crown = final_world == SPECIAL_8_COURSE_LIST && pos[0] == 36950.0f && pos[2] == -17000.0f;
    if (!castle && !crown) return;
    memcpy(g_mem + sp + 0x30, g_mem + sp + 0x10, 8);
    msr_receipt("2P test: %s spawn beside the final flagpole", castle ? "World 8 final castle" : "Special 8-Crown");
}

// Two players need a second set of character models in the scene resource heap.
u32 msr_coop_scene_heap(u32 size, u32 stage) {
    if (!test_enabled()) return size;
    // Leave more room for the actor subheaps in the final arena, including
    // when the arena is entered through the castle door.
    if (stage && !strcmp((const char*)(g_mem + stage), "KoopaLastStage")) {
        if (trace_positions) msr_receipt("2P test: final castle scene resource heap %u bytes before co-op reserve", size);
        return size + 0x180000u;
    }
    return size + 0x200000u;
}

#ifdef _WIN32
static u32 current_heap_largest_block(Cpu* cpu, u32 alignment) {
    Cpu guest = *cpu;
    guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
    guest.r[14] = 0;
    msr_call_indirect(&guest, 0x293080u);
    u32 heap = guest.r[0];
    if (!in_heap(heap)) return 0;
    guest.r[1] = alignment;
    guest.r[14] = 0;
    msr_call_indirect(&guest, rd32(rd32(heap) + 0x38));  // Largest block at this alignment.
    return guest.r[0];
}

int msr_coop_defer_map_preload(Cpu* cpu, u32 size, u32 stage) {
    if (!test_enabled()) return 0;
    u32 available = current_heap_largest_block(cpu, 4);
    if (available >= ((size + 3u) & ~3u)) return 0;
    msr_receipt("2P: deferred course preload for %.48s (%u bytes needed, largest block %u bytes)",
                stage ? (const char*)(g_mem + stage) : "course", size, available);
    return 1;
}

static u32 scene_group_subheaps(u32 group, u32 from) {
    u32 count = rd32(group + 0xC), components = rd32(group + 0x10), subheaps = 0;
    for (u32 i = from; i < count; i++) {
        u32 component = rd32(components + 4 * i);
        if (rd32(rd32(component) + 0xC) == 0x1E0568u)
            subheaps += rd32(component + 0x24);
    }
    return subheaps;
}

static u32 scene_subheaps_remaining(u32 sp, u32 component, u32 index) {
    u32 left = rd32(component + 0x24) - index;
    if (rd32(sp + 0x1Cu) != 0x1E73CCu) return left;
    // Read the scene group and iterator saved by the component initializer.
    left += scene_group_subheaps(rd32(sp + 4), rd32(sp + 8) + 1);
    if (rd32(sp + 0x34u) != 0x1E2060u) return left;
    // The group initializer likewise saved the scene's group-list iterator.
    u32 scene = rd32(sp + 0x24u), groups = rd32(scene + 0x20);
    for (u32 i = rd32(sp + 0x28u) + 1; i < rd32(scene + 0x1C); i++)
        left += scene_group_subheaps(rd32(groups + 4 * i), 0);
    return left;
}
#endif

int msr_coop_final_castle_active(void) {
    return final_castle_loading && msr_coop_has_players();
}

void msr_coop_final_castle_postfight(void) {
    if (!msr_coop_final_castle_active()) return;
    // KoopaLast raises SwitchDeadOn 250 when defeated. The final approach and
    // goal actors read the same switch to appear in their post-fight state.
    const u32 bowser_defeated = 250;
    u32 manager = rd32(SCENE_MANAGER);
    u32 scene = in_heap(manager) ? rd32(manager + 0x54) : 0;
    u32 switches = in_heap(scene) ? rd32(scene + 0x34) : 0;
    if (!in_heap(switches) || rd32(switches + 8) <= bowser_defeated) return;
    u32 flags = rd32(switches + 4);
    if (!in_heap(flags) || !in_heap(flags + bowser_defeated)) return;
    wr8(flags + bowser_defeated, 1);
    msr_receipt("2P test: World 8 final castle set to the post-Bowser state");
}

u32 msr_coop_scene_subheap(Cpu* cpu, u32 size, u32 owner, u32 index) {
    // The final arena loads both gameplay characters and both cutscene models.
    if (msr_coop_final_castle_active() ||
        (demo_kind == DEMO_KOOPA_LAST && demo_scene == msr_scene_changes))
        return 0x2A000u;
#ifdef _WIN32
    if (test_enabled()) {
        // Leave room in the frame heap for the remaining groups and their bookkeeping.
        const u32 metadata_per_group = 0x100u;
        const u32 scene_margin = 0x20000u;
        u32 left = scene_subheaps_remaining(cpu->r[13], owner, index);
        u32 available = current_heap_largest_block(cpu, 16);
        if (left && available > scene_margin) {
            u32 budget = (available - scene_margin) / left;
            if (budget >= 0x30000u + metadata_per_group && budget < size + metadata_per_group) {
                u32 reduced = (budget - metadata_per_group) & ~0xFFFu;
                static unsigned logged_scene = ~0u;
                if (trace_positions && logged_scene != msr_scene_changes) {
                    logged_scene = msr_scene_changes;
                    msr_receipt("2P test: scene subheaps start at %u bytes (%u groups, %u bytes available)",
                                reduced, left, available);
                }
                return reduced;
            }
        }
    }
#else
    (void)cpu;
    (void)owner;
    (void)index;
#endif
    return size;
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
    map_one = map_two = 0;
    map_recovery_player = map_recovery_slot = -1;
    if (primary == mario && player_scene == COURSE_ID) {
        // The course made again (a restart after a miss): Luigi's old actor is gone with it.
        course_runs = (course_runs + 1) & 63u;
        pipe_rider = 0;
        memset(pending_moves, 0, sizeof pending_moves);
        msr_receipt("2P: the course starts again at %.2fs", sched_now_ns() / 1e9);
    }
    mario = primary;
    memset(&telescope, 0, sizeof telescope);
    atomic_store_explicit(&telescope_second_controller, 0, memory_order_relaxed);
    entered_course = 1;
    course_entrance = 1;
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
            player_two_step(cpu, 0x131AB4u);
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

void msr_coop_hint_create(Cpu* cpu, u32 primary, u32 room, u32 spawn, u32 config) {
    if (!test_enabled()) return;
    hint_spawn = 1;
    msr_coop_create(cpu, primary, rd32(primary + 0x84), room, spawn, config);
    house_course = COURSE_ID;
    hint_spawn = 0;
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
        if (final_world && final_map_ready) {
            u64 since_map = ns - final_map_ready;
            // A new profile has only the first course open. Keep trying right and
            // confirm while the opening world-map sequence hands control back.
            if (since_map < 5000000000ull || ns >= boot_timeout) return;
            u64 phase = (since_map - 5000000000ull) % 2200000000ull;
            if (phase < 950000000ull) msr_circle_x = 156;
            if (phase >= 1400000000ull && phase < 1850000000ull) msr_buttons |= 3u;
            return;
        }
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

