// MSR-nx: hid and gsp::Gpu services, first version: the requests that hand out handles and shared
// memory. Input and the GPU behind them come later. Layouts follow fearkov/zakuro (MIT) hid.rs and
// gsp.rs and 3dbrew.
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "frame_plan.h"
#include "eye_reuse.h"
#include "capture.h"
#include <string.h>
#include "hle.h"
#include "msr_log.h"
#include "sched.h"
#include "pica.h"
#ifdef __SWITCH__
#include "../probe/coop_hud.h"
#endif

static u32 g_hid_mem, g_hid_events[5];
static u32 g_gsp_mem, g_gsp_event;
static int g_gsp_registered;

// ---- hid: the pad and touch screen sections of the shared memory, written every frame --------
// Layout (3dbrew "HID Shared Memory", fearkov/zakuro hid.rs): each section starts with the tick its
// ring last started over at, the one before, and the index of the newest entry; the pad section
// keeps the held buttons at 0x1C and eight 0x10-byte entries from 0x28 (held, pressed, released,
// circle pad x, y); the touch section at 0xA8 keeps eight 8-byte entries from 0xC8.
// Probe: MSR_RESLOG=1 logs the game's resource loads, searches, misses and holder clears (the
// pre-patches in tools/gen/generate.py). On the Switch it returns at once.
void msr_dbg_res(int kind, u32 a, u32 b) {
#ifdef __SWITCH__
    (void)kind; (void)a; (void)b;
#else
    static int on = -1;
    static char key[96];
    if (on < 0) on = getenv("MSR_RESLOG") != 0;
    if (!on) return;
    char s[96] = {0};
    static u32 lr6;
    if (kind == 6) { lr6 = a; return; }
    if (kind == 10 || kind == 11) {
        msr_log("res: list obj %08X method %s r1 %08X flag54 %u (from %08X)", a, kind == 10 ? "vt5" : "vt2", b, rd8(a + 0x54), lr6);
        return;
    }
    if (kind == 9) {   // a load job made (F_001BF658): who asked, from the guest stack
        void guest_stack_walk_pub(u32 sp, u32* out, int n);
        u32 st[10];
        guest_stack_walk_pub(a, st, 10);
        msr_log("res: job from lr %08X stack %08X %08X %08X %08X %08X %08X %08X %08X", b, st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7]);
        return;
    }
    if (kind >= 15 && kind <= 17) {
        if (kind == 15) msr_log("res: resident loader %08X state %u busy %u (from %08X)", a, rd8(a + 4), rd8(a + 5), b);
        else msr_log("res: %s (from %08X)", kind == 16 ? "file cache cleared" : "scene end", b);
        return;
    }
    if (kind >= 12 && kind <= 14) {   // the preload manager: lookups (F_00109264) and new requests (F_00289C50)
        if (kind == 13) { msr_log("res:   preload lookup -> %08X state %u", a, a ? rd32(a + 0x50) : 0); return; }
        char nm[96] = {0};
        u32 p = rd32(a + 4);
        for (int k = 0; k < 95 && p; k++) { nm[k] = (char)rd8(p + k); if (!nm[k]) break; }
        u32 arr = kind == 12 ? rd32(b + 4) : b;
        msr_log("res: preload %s %s (array %08X count %u)", kind == 12 ? "lookup" : "request", nm, arr, rd32(arr + 8));
        return;
    }
    if (kind == 7 || kind == 8) {   // the file loader's search (F_00289C98): fp = request (+4 its name), r6 = loader
        char nm[96] = {0};
        u32 p = rd32(a + 4);
        for (int k = 0; k < 95 && p; k++) { nm[k] = (char)rd8(p + k); if (!nm[k]) break; }
        if (kind == 7) { msr_log("res: file reuse %s", nm); return; }
        u32 sent = b + 0x34, e = rd32(b + 0x38);
        int n = 0; char first[200] = {0}; int fl = 0;
        while (e != sent && e && n < 4000) {
            u32 ent = rd32(e + 8);
            if (n < 3 && ent) {
                u32 q = rd32(ent + 0x24); char t[48] = {0};
                for (int k = 0; k < 47 && q; k++) { t[k] = (char)rd8(q + k); if (!t[k]) break; }
                fl += snprintf(first + fl, sizeof first - fl, " [%s]", t);
            }
            e = rd32(e + 4); n++;
        }
        msr_log("res: file miss %s (loader %08X, %d in its list:%s)", nm, b, n, first);
        return;
    }
    if (kind == 1 || kind == 2 || kind == 5) {
        u32 p = rd32(a + 4);
        for (int k = 0; k < 95 && p; k++) { s[k] = (char)rd8(p + k); if (!s[k]) break; }
    }
    if (kind == 1) msr_log("res: load %s (job %08X)", s, b);
    static u32 mgr;
    if (kind == 2) { snprintf(key, sizeof key, "%s", s); mgr = b; }
    else if (kind == 3) {
        char hl[400]; int n = 0;
        u32 arr = rd32(mgr), cap = rd32(mgr + 4), start = rd32(mgr + 8), cnt = rd32(mgr + 12);
        for (u32 k = 0; k < cnt && k < 16 && n < 360; k++) {
            u32 i = start + k; if (i >= cap) i -= cap;
            u32 h = rd32(arr + 4 * i), root = rd32(h + 0x90);
            n += snprintf(hl + n, sizeof hl - n, " %08X:%08X/%u", h, root, rd32(h + 0x9C));
        }
        msr_log("res: not found %s; holders%s", key, hl);
    }
    else if (kind == 5) msr_log("res: register %s into holder %08X (from %08X)", s, b, lr6);
    else msr_log("res: holder push %08X (%08X)", a, b);
#endif
}
// Item box cheat (port menu: msr_cheat_item, 0 off, else the item). The record's item (what a scene
// starts with) is kept by port_menu.c; in a course, once the box has been used, the item goes back in
// through the game's own path: the live value (F_0025BB58's copy, +8) and the box HUD's item
// (F_0015897C: the item's model shown; the HUD recorded when F_00158A00 makes it, generate.py
// 0x158A38). Run on the game's thread once a course frame (generate.py 0x140408, the camera's turn).
volatile int msr_cheat_item;
u32 msr_item_hud;
void F_0015897C(Cpu* __restrict c);
static int heap_ptr(u32 a) { return a >= 0x14000000u && a < 0x18000000u - 0x200u; }
u32 msr_item_live(void) {   // the course's live copy: +0 coins, +4 power-up, +8 item box
    u32 p = rd32(0x3E23C4u);
    static const u16 path[4] = {0x14, 0x1C, 0x90, 0x1B0};
    for (int k = 0; k < 4; k++) { if (!heap_ptr(p)) return 0; p = rd32(p + path[k]); }
    if (!heap_ptr(p)) return 0;
    u32 live = rd32(p + 0x24);
    return heap_ptr(live) ? live : 0;
}
void msr_course_frame(Cpu* c) {
    static int diff;
    int want = msr_cheat_item;
    if (!want) { diff = 0; return; }
    u32 live = msr_item_live();
    if (!live) return;
    { static int last = -1; int v = rd8(live + 8); if (v != last) { last = v; msr_log("cheat: course item box %d", v); } }
    if (rd8(live + 8) == (u8)want) { diff = 0; return; }
    if (++diff < 36) return;   // about a second: the box's own use (or stock) animation first
    diff = 0;
    wr8(live + 8, (u8)want);
    u32 h = msr_item_hud;
    if (!heap_ptr(h) || rd32(h) != 0x3C9D48u) return;   // the box HUD (its vtable) of this course
    u32 sv[16]; memcpy(sv, c->r, sizeof sv);
    c->r[0] = h; c->r[1] = (u32)want; c->r[14] = 0x140408u;
    F_0015897C(c);   // the box shows that item (its model from the HUD's table, its appear animation)
    memcpy(c->r, sv, sizeof sv);
    static unsigned n;
    if (n++ < 8) msr_receipt("cheat: item box refilled with item %d", want);
}
volatile u32 msr_cheat_moonjump;   // port menu cheat: upward speed (float bits, 0 off), read by the patch at 0x258EA4 (tools/gen/generate.py)
u32 msr_buttons;                 // set by the platform layer (Switch input, probe script)
s16 msr_circle_x, msr_circle_y;
int msr_touch_down;
u16 msr_touch_x, msr_touch_y;
// Motion (Switch: the controller's motion sensor, main_nx.c): the 3DS gyroscope's raw values (raw /
// GetGyroscopeLowRawToDpsCoefficient, 9.2 here, = degrees a second) and the accelerometer's (512 = 1 g).
s16 msr_gyro[3], msr_accel[3];

// Rumble (a 3DS has none): the game's sound effects by name (F_002710B8, play by name; pre-patch in
// tools/gen/generate.py) set a rumble the Switch layer plays (main_nx.c): strength 0..1 and length.
// Landings, coins and other frequent sounds are left out.
void msr_bad_node(u32 node, u32 owner) {
    static unsigned n;
    if (n++ < 8) msr_receipt("layout: animation list of %08X reached a bad node %08X; stopped there", owner, node);
}
float msr_wide_aspect = 1.0f;
// Widescreen (generate.py 0x2DC68C): the world camera's frustum (left, right, bottom, top, near, far,
// just set from the camera) gets msr_wide_cull_k (16/15 with widescreen on, main_nx.c; probe:
// MSR_WIDE_CULL) the width before its matrices are built. msr_world_xs is the projection's x scale
// that results (2 near / (right - left)): the renderer finds it among a draw's vertex constants to
// tell the world camera's draws (already wider) from the rest (squeezed).
float msr_wide_cull_k = 1.0f;
volatile float msr_world_xs;
#define XS_N 6
static volatile float g_xs[XS_N];
static volatile unsigned g_xs_at[XS_N], g_xs_tick;
// |v| is the x scale of one of the cameras set in the last 64 camera updates
int msr_world_xs_match(float v) {
    if (v < 0) v = -v;
    for (int i = 0; i < XS_N; i++) {
        float xs = g_xs[i];
        if (xs <= 0.f || g_xs_tick - g_xs_at[i] > 64u) continue;
        float d = v - xs;
        if (d < xs * 1e-4f && d > -xs * 1e-4f) return 1;
    }
    return 0;
}
void msr_wide_world(u32 fr) {
#ifndef __SWITCH__
    static int init;
    if (!init) { init = 1; const char* e = getenv("MSR_WIDE_CULL"); if (e) msr_wide_cull_k = (float)atof(e); }
#endif
    float v[6];
    for (int i = 0; i < 6; i++) { u32 w = rd32(fr + 4u * i); memcpy(&v[i], &w, 4); }
#ifndef __SWITCH__
    { static int cw = -1; if (cw < 0) cw = getenv("MSR_CAM_STACK") != 0;   // probe: who sets the world camera
      if (cw) {
        void guest_stack_walk_pub(u32 sp, u32* out, int n);
        Cpu* cc = sched_current_cpu(); u32 st[14] = {0};
        if (cc) guest_stack_walk_pub(cc->r[13], st, 14);
        char ln[200]; int o = 0; for (int k = 0; k < 14; k++) o += snprintf(ln + o, sizeof ln - o, " %08X", st[k]);
        msr_receipt("camstack: %08X l %g r %g b %g t %g:%s", fr, v[0], v[1], v[2], v[3], ln);
      } }
#endif
    if (msr_wide_cull_k != 1.0f) {
        v[0] *= msr_wide_cull_k; v[1] *= msr_wide_cull_k;
        for (int i = 0; i < 2; i++) { u32 w; memcpy(&w, &v[i], 4); wr32(fr + 4u * i, w); }
    }
    msr_world_xs = v[1] != v[0] ? 2.f * v[4] / (v[1] - v[0]) : 0.f;
    {   // a scene can have several of these cameras in a frame (the World map: the map and the item box's item)
        g_xs_tick++;
        int at = 0;
        for (int i = 0; i < XS_N; i++) { if (g_xs[i] == msr_world_xs) { at = i; break; } if (g_xs_at[i] < g_xs_at[at]) at = i; }
        g_xs[at] = msr_world_xs; g_xs_at[at] = g_xs_tick;
    }
    static unsigned n;
#ifndef __SWITCH__
    { static float seen[24]; static unsigned ns; unsigned i; for (i = 0; i < ns; i++) if (seen[i] == msr_world_xs) break;
      if (i == ns && ns < 24) { seen[ns++] = msr_world_xs; extern u64 sched_now_ns(void); msr_log("widescreen: at %us camera %08X frustum l %g r %g b %g t %g n %g (x scale %g)", (unsigned)(sched_now_ns() / 1000000000ull), fr, v[0], v[1], v[2], v[3], v[4], msr_world_xs); } }
#endif
    if (n++ < 3) msr_log("widescreen: world camera frustum l %g r %g b %g t %g n %g f %g (x scale %g)", v[0], v[1], v[2], v[3], v[4], v[5], msr_world_xs);
}
#ifdef MSR_RDWATCH
u32 msr_wrw_lo, msr_wrw_n;
extern u32 msr_rdw_lo, msr_rdw_n;
static float g_wrval_lo = 1, g_wrval_hi = -1;
static double g_wrnew_split = -1, g_wrnew_end;
void msr_wrw_hit(u32 a, u32 v, const char* fn) {
    if (g_wrnew_split >= 0) {   // functions that first write anything between the two times
        extern u64 sched_now_ns(void); double t = sched_now_ns() / 1e9;
        static const char* ef[16384]; static unsigned ne; static const char* lf[1024]; static unsigned nl;
        if (t > g_wrnew_end) return;
        for (unsigned i = 0; i < ne; i++) if (ef[i] == fn) return;
        if (t < g_wrnew_split) { if (ne < 16384) ef[ne++] = fn; return; }
        for (unsigned i = 0; i < nl; i++) if (lf[i] == fn) return;
        if (nl < 1024) lf[nl++] = fn;
        msr_log("wrnew: %s writes %08X = %08X (t %.3f)", fn, a, v, t);
        return;
    }
    static struct { const char* fn; u32 a; } seen[256]; static unsigned n;
    if (g_wrval_lo <= g_wrval_hi) { float f; memcpy(&f, &v, 4); if (!(f >= g_wrval_lo && f <= g_wrval_hi)) return;
        extern u64 sched_now_ns(void); double t = sched_now_ns() / 1e9;
        static const char* ef[4096]; static unsigned ne; static const char* lf[512]; static unsigned nl;
        if (t < 28.5) { for (unsigned i = 0; i < ne; i++) if (ef[i] == fn) return; if (ne < 4096) ef[ne++] = fn; return; }
        for (unsigned i = 0; i < ne; i++) if (ef[i] == fn) return;
        for (unsigned i = 0; i < nl; i++) if (lf[i] == fn) return;
        if (nl < 512) lf[nl++] = fn;
        msr_log("wrwatch: LATE %s writes %08X = %g (t %.2f)", fn, a, f, t);
        { extern const char* msr_trace_ring[64]; extern unsigned msr_trace_pos;
          for (int k = 1; k <= 63; k++) msr_log("wrwatch:   entered before: %s", msr_trace_ring[(msr_trace_pos - k) & 63]); }
        return; }
    for (unsigned i = 0; i < n; i++) if (seen[i].fn == fn && seen[i].a == a) return;
    float f; memcpy(&f, &v, 4);
    if (n < 256) { seen[n].fn = fn; seen[n].a = a; n++; msr_log("wrwatch: %s writes %08X = %08X (%g)", fn, a, v, f); }
}
__attribute__((constructor)) static void wrw_init(void) {
    const char* e = getenv("MSR_WRW"); if (e) sscanf(e, "%x,%x", &msr_wrw_lo, &msr_wrw_n);
    e = getenv("MSR_RDW"); if (e) sscanf(e, "%x,%x", &msr_rdw_lo, &msr_rdw_n);
    e = getenv("MSR_WRVAL"); if (e) sscanf(e, "%f,%f", &g_wrval_lo, &g_wrval_hi);
    e = getenv("MSR_WRNEW"); if (e) sscanf(e, "%lf,%lf", &g_wrnew_split, &g_wrnew_end);
}
u32 msr_rdw_lo, msr_rdw_n;
void msr_rdw_hit(u32 a, const char* fn) {
    static struct { const char* fn; u32 off; } seen[512]; static unsigned n;
    u32 off = a - msr_rdw_lo;
    for (unsigned i = 0; i < n; i++) if (seen[i].fn == fn && seen[i].off == off) return;
    if (n < 512) { seen[n].fn = fn; seen[n].off = off; n++; msr_log("rdwatch: %s reads +%X", fn, off); }
}
#endif
// The top cameras' latest projections (rows of 4 floats, as the game built them): dk_pica.c compares
// a draw's vertex uniforms with them to tell the main cameras' draws from other 3D draws.
float msr_main_proj[2][16];
volatile unsigned msr_main_proj_seq;
void msr_main_proj_set(int slot, u32 addr) {
    for (int i = 0; i < 16; i++) { u32 w = rd32(addr + 4 * i); memcpy(&msr_main_proj[slot][i], &w, 4); }
    msr_main_proj_seq++;
}   // widescreen: the top cameras' aspect factor (pre-patches at 0x1E44B4 / 0x1E4614; main_nx.c)
// Right stick camera, up and down (generate.py 0x140408, once a course frame, r1 the camera's data
// for this frame, a struct on the game's stack: +0x34 its position, +0x40 the point it looks at,
// rebuilt every frame): the position is turned about the look-at point around the sideways axis by
// an angle that grows while the stick is held (up to 60 degrees a second, 40 degrees at most) and
// eases back to nothing when it is let go, as the game's own sideways turn does. The camera stays
// between 5 and 80 degrees above the look-at point.
volatile float msr_cam_stick_y;
static float g_cam_pitch;   // degrees, + raises the camera
#include <math.h>
static float rdf(u32 a) { u32 w = rd32(a); float f; memcpy(&f, &w, 4); return f; }
static void wrf(u32 a, float f) { u32 w; memcpy(&w, &f, 4); wr32(a, w); }
void msr_cam_pitch(u32 cam) {
    extern volatile int msr_cam_mode;
    float sy = msr_cam_mode ? msr_cam_stick_y : 0.f;
    if (sy != 0.f) {
        g_cam_pitch += sy * 2.0f;
        if (g_cam_pitch > 40.f) g_cam_pitch = 40.f;
        if (g_cam_pitch < -40.f) g_cam_pitch = -40.f;
    } else {
        g_cam_pitch *= 0.85f;
        if (fabsf(g_cam_pitch) < 0.05f) g_cam_pitch = 0.f;
    }
    if (g_cam_pitch == 0.f || cam < 0x08000000u || cam >= 0x18000000u - 0x60u) return;
    float px = rdf(cam + 0x34), py = rdf(cam + 0x38), pz = rdf(cam + 0x3C);
    float tx = rdf(cam + 0x40), ty = rdf(cam + 0x44), tz = rdf(cam + 0x48);
    float dx = px - tx, dy = py - ty, dz = pz - tz;
    float hor = sqrtf(dx * dx + dz * dz), dist = sqrtf(dx * dx + dy * dy + dz * dz);
    if (!(dist > 1.f) || !(hor > 0.01f)) return;
    const float rad = 3.14159265f / 180.f;
    float elev = atan2f(dy, hor), ne = elev + g_cam_pitch * rad;
    if (ne < 5.f * rad) ne = elev < 5.f * rad ? elev : 5.f * rad;
    if (ne > 80.f * rad) ne = elev > 80.f * rad ? elev : 80.f * rad;
    float k = dist * cosf(ne) / hor;
    wrf(cam + 0x34, tx + dx * k); wrf(cam + 0x38, ty + dist * sinf(ne)); wrf(cam + 0x3C, tz + dz * k);
}
// Right stick camera (generate.py 0x140460): main_nx.c sets the stick (-1..1, reversed already when
// asked) and the mode (port menu: 0 off, else on). The value F_00140408 eases toward is the turn the
// camera makes each frame (the D-pad holds it at 30 while pressed; let go, the game's camera swings
// back behind Mario by itself), so the stick works as an analog D-pad: its tilt is the turning
// speed, up to the D-pad's, and the D-pad and the stick together never turn faster than that.
volatile float msr_cam_stick;
volatile int msr_cam_mode;
static float g_cam_off;
volatile int msr_cam_recentre;   // (kept for the right stick click; the camera recentres by itself)
u32 msr_cam_target(u32 bits) {
    float t; memcpy(&t, &bits, 4);
    msr_cam_recentre = 0;
    if (msr_cam_mode && msr_cam_stick != 0.f) {
        t -= msr_cam_stick * 30.0f;
        if (t > 30.f) t = 30.f;
        if (t < -30.f) t = -30.f;
    }
    memcpy(&bits, &t, 4);
    return bits;
}
void msr_cam_reset(void) { g_cam_off = 0; }
volatile float msr_rumble_amp;
volatile unsigned msr_rumble_ms, msr_rumble_seq;
void msr_se_played(u32 nameref) {
    u32 np = rd32(nameref + 4);
    if (np < 0x100000u || np >= 0x20000000u) return;
    const char* n = (const char*)(g_mem + np);
#ifndef __SWITCH__
    if (getenv("MSR_SELOG")) { static unsigned k; if (k++ < 400) msr_log("se: %.40s", n); }
#endif
    if (n[0] != 'S' || n[1] != 'e') {   // music and other streams: each start in the receipt (a tune starting over shows here)
        static unsigned nl; extern u64 sched_now_ns(void);
        if (nl < 300) { nl++; msr_receipt("sound: \"%.40s\" started at %.1f s", n, sched_now_ns() / 1e9); }
        return;
    }
    static const struct { const char* part; float amp; unsigned ms; } k[] = {
        {"LastDamage", 1.0f, 450},   // a life lost
        {"Damage", 0.8f, 250},       // the player hurt (SePmDamageS, SePvDamageS)
        {"HipDropLand", 0.6f, 120}, {"HipDropHit", 0.6f, 120},
        {"Explo", 0.7f, 220}, {"Bomb", 0.6f, 180},
        {"Break", 0.45f, 110},       // blocks, boards, boxes
        {"BeatEnemy", 0.35f, 70}, {"Stamp", 0.35f, 70}, {"Tread", 0.35f, 70},
        {"KickKoura", 0.3f, 60},     // a kicked shell
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
        if (strstr(n, k[i].part)) {
            msr_rumble_amp = k[i].amp; msr_rumble_ms = k[i].ms; msr_rumble_seq++;
            static unsigned logged;
            if (logged++ < 20) msr_log("rumble: %s (%.2f, %u ms)", n, k[i].amp, k[i].ms);
            return;
        }
}

static void hid_section_header(u32 sec, u32 index, u64* ticks) {
    u64 now = sched_now_ns() / 1000 * 268111856ull / 1000000;
    if (index == 0) { ticks[1] = ticks[0]; ticks[0] = now; }
    wr32(sec, (u32)ticks[0]); wr32(sec + 4, (u32)(ticks[0] >> 32));
    wr32(sec + 8, (u32)ticks[1]); wr32(sec + 12, (u32)(ticks[1] >> 32));
    wr32(sec + 0x10, index);
}

#if defined(MSR_WINDOWS_FRONTEND) || defined(__SWITCH__)
int msr_player_picker_poll(u32 buttons, s16 x, s16 y, int touch, u16 tx, u16 ty);
#endif
#ifdef __SWITCH__
void msr_nx_update_coop_input(u32 primary, int picker_owns_input);
#endif

// The 3DS reserve uses a touch. Keep the controller owner through the
// synthetic tap and release, when the game's button accepts the action.
static atomic_uint reserve_request;
static unsigned reserve_touch_frames, reserve_owner, reserve_scene;
static u64 reserve_owner_until;
extern volatile unsigned msr_scene_changes;

void msr_request_reserve(unsigned player) {
    unsigned pending = 0;
    atomic_compare_exchange_strong_explicit(&reserve_request, &pending, player,
                                            memory_order_relaxed, memory_order_relaxed);
}

unsigned msr_take_reserve_owner(void) {
    unsigned owner = reserve_owner;
    reserve_owner = 0;
    if (reserve_scene != msr_scene_changes || sched_now_ns() > reserve_owner_until) return 0;
    return owner;
}

static void hid_reserve_touch(int blocked, int* touch, u16* x, u16* y) {
    unsigned request = atomic_exchange_explicit(&reserve_request, 0, memory_order_relaxed);
    if (blocked || *touch || reserve_scene != msr_scene_changes) {
        reserve_touch_frames = reserve_owner = 0;
        reserve_scene = msr_scene_changes;
        if (blocked || *touch) return;
    }
    if (!reserve_touch_frames && request) {
        reserve_touch_frames = 7;  // six held samples and one release sample
        reserve_owner = request;
        reserve_owner_until = sched_now_ns() + 1000000000ull;
    }
    if (reserve_touch_frames && --reserve_touch_frames) {
        *touch = 1;
        *x = 160;
        *y = 125;
    }
}

static void hid_update(void) {
    static u32 prev, pad_i, touch_i;
    static u64 pad_ticks[2], touch_ticks[2];
    KObject* o = g_hid_mem ? k_get(g_hid_mem) : 0;
    if (!o || !o->addr) return;
    u32 base = o->addr;
    u32 b = msr_buttons & 0xFFF;
    s16 x = msr_circle_x, y = msr_circle_y;
    int touch = msr_touch_down;
    u16 tx = msr_touch_x, ty = msr_touch_y;
    int picker_owns_input = 0;
#if defined(MSR_WINDOWS_FRONTEND) || defined(__SWITCH__)
    picker_owns_input = msr_player_picker_poll(b, x, y, touch, tx, ty);
#ifdef __SWITCH__
    msr_nx_update_coop_input(b, picker_owns_input);
#endif
    if (picker_owns_input) {
        b = 0;
        x = y = 0;
        touch = 0;
    }
#endif
    hid_reserve_touch(picker_owns_input, &touch, &tx, &ty);
    if (x > 75) b |= 1u << 28;
    if (x < -75) b |= 1u << 29;
    if (y > 75) b |= 1u << 30;
    if (y < -75) b |= 1u << 31;
    u32 pressed = b & ~prev, released = prev & ~b;
    prev = b;
    pad_i = (pad_i + 1) % 8;
    hid_section_header(base, pad_i, pad_ticks);
    wr32(base + 0x1C, b);
    u32 e = base + 0x28 + 0x10 * pad_i;
    wr32(e, b); wr32(e + 4, pressed); wr32(e + 8, released);
    wr16(e + 12, (u16)x); wr16(e + 14, (u16)y);
    touch_i = (touch_i + 1) % 8;
    hid_section_header(base + 0xA8, touch_i, touch_ticks);
    u32 t = base + 0xA8 + 0x20 + 8 * touch_i;
    wr16(t, touch ? tx : 0); wr16(t + 2, touch ? ty : 0);
    wr32(t + 4, touch ? 1 : 0);
    // accelerometer (0x108: eight 6-byte x, y, z entries from +0x20) and gyroscope (0x158: 32 from
    // +0x20), the layout the game's hid library reads (pointers to 0x108 and 0x158 at 0x1F39B8);
    // +0x18 holds the newest raw sample too
    static u32 acc_i, gyr_i;
    static u64 acc_ticks[2], gyr_ticks[2];
    acc_i = (acc_i + 1) % 8;
    hid_section_header(base + 0x108, acc_i, acc_ticks);
    for (int k = 0; k < 3; k++) { wr16(base + 0x108 + 0x18 + 2 * k, (u16)msr_accel[k]); wr16(base + 0x108 + 0x20 + 6 * acc_i + 2 * k, (u16)msr_accel[k]); }
    gyr_i = (gyr_i + 1) % 32;
    hid_section_header(base + 0x158, gyr_i, gyr_ticks);
    for (int k = 0; k < 3; k++) { wr16(base + 0x158 + 0x18 + 2 * k, (u16)msr_gyro[k]); wr16(base + 0x158 + 0x20 + 6 * gyr_i + 2 * k, (u16)msr_gyro[k]); }
    sched_wake(g_hid_events[0]);
    sched_wake(g_hid_events[1]);
    sched_wake(g_hid_events[2]);
    sched_wake(g_hid_events[3]);
}

// Probe input script, MSR_INPUT="START@6.0-6.3,A@9-9.2": buttons held over game-time ranges.
static void probe_script(void) {
    static const char* names[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
    const char* e = getenv("MSR_INPUT");
    if (!e) return;
    double now = sched_now_ns() / 1e9;
    u32 b = 0;
    s16 cx = 0, cy = 0;
#ifdef _WIN32
    extern s16 msr_luigi_circle_x, msr_luigi_circle_y;
    void msr_coop_set_revive_a(unsigned held);
    void msr_coop_set_second_pad_buttons(u32 buttons);
    u32 second_buttons = 0;
    s16 lx = 0, ly = 0;
#endif
    float rsx = 0, rsy = 0;
    int touch = 0;
    static unsigned reserve_held;
    unsigned reserve = 0;
    char buf[2048];
    snprintf(buf, sizeof buf, "%s", e);
    for (char* tok = strtok(buf, ","); tok; tok = strtok(0, ",")) {
        char name[16]; double t0, t1; int tx, ty;
        if (sscanf(tok, "T%d_%d@%lf-%lf", &tx, &ty, &t0, &t1) == 4) {   // T<x>_<y>: a touch anywhere on the bottom screen
            if (now >= t0 && now < t1) { msr_touch_down = 1; msr_touch_x = tx; msr_touch_y = ty; touch = 1; }
            continue;
        }
        if (sscanf(tok, "%15[A-Z]@%lf-%lf", name, &t0, &t1) != 3) continue;
        for (int k = 0; k < 12; k++)
            if (!strcmp(name, names[k]) && now >= t0 && now < t1) b |= 1u << k;
        if (now >= t0 && now < t1) {   // circle pad: CRIGHT, CLEFT, CUP, CDOWN
            if (!strcmp(name, "CRIGHT")) cx = 150;
            if (!strcmp(name, "CLEFT")) cx = -150;
            if (!strcmp(name, "CUP")) cy = 150;
            if (!strcmp(name, "CDOWN")) cy = -150;
#ifdef _WIN32
            if (!strcmp(name, "LRIGHT")) lx = 156;
            if (!strcmp(name, "LLEFT")) lx = -156;
            if (!strcmp(name, "LUP")) ly = 156;
            if (!strcmp(name, "LDOWN")) ly = -156;
            if (!strcmp(name, "LA")) second_buttons |= 1u;
            if (!strcmp(name, "LB")) second_buttons |= 2u;
            if (!strcmp(name, "LL")) second_buttons |= 0x200u;
            if (!strcmp(name, "LR")) second_buttons |= 0x100u;
#endif
            if (!strcmp(name, "RESERVEONE")) reserve |= 1u;
            if (!strcmp(name, "RESERVETWO")) reserve |= 2u;
            if (!strcmp(name, "TOUCHITEM")) { msr_touch_down = 1; msr_touch_x = 160; msr_touch_y = 125; touch = 1; }   // the item box
            if (!strcmp(name, "RSLEFT")) rsx = -1.f;   // the right stick camera (Switch only otherwise)
            if (!strcmp(name, "RSRIGHT")) rsx = 1.f;
            if (!strcmp(name, "RSUP")) rsy = 1.f;
            if (!strcmp(name, "RSDOWN")) rsy = -1.f;
        }
    }
    unsigned reserve_pressed = reserve & ~reserve_held;
    reserve_held = reserve;
    if (reserve_pressed) msr_request_reserve((reserve_pressed & 1u) ? 1u : 2u);
    msr_circle_x = cx;
    msr_circle_y = cy;
#ifdef _WIN32
    msr_luigi_circle_x = lx && ly ? lx * 110 / 156 : lx;
    msr_luigi_circle_y = lx && ly ? ly * 110 / 156 : ly;
    msr_coop_set_revive_a((b & 1u) | ((second_buttons & 1u) << 1));
    msr_coop_set_second_pad_buttons(second_buttons);
#endif
    msr_cam_stick = rsx;
    { extern volatile float msr_cam_stick_y; msr_cam_stick_y = rsy; }
    if (getenv("MSR_CAM")) msr_cam_mode = atoi(getenv("MSR_CAM"));
    if (getenv("MSR_ITEM")) msr_cheat_item = atoi(getenv("MSR_ITEM"));
    if (!touch && getenv("MSR_INPUT") && (strstr(getenv("MSR_INPUT"), "TOUCHITEM") || strstr(getenv("MSR_INPUT"), ",T") || !strncmp(getenv("MSR_INPUT"), "T", 1))) msr_touch_down = 0;
    {   // MSR_MEMDUMP="t1,t2,...": the game's data/bss and linear heap to <run>/mem_<t>.bin (cheat hunting)
        static double done_t = -1;
        const char* md = getenv("MSR_MEMDUMP");
        if (md) {
            char mb[256];
            snprintf(mb, sizeof mb, "%s", md);
            for (char* tk = strtok(mb, ","); tk; tk = strtok(0, ",")) {
                double t = atof(tk);
                if (now >= t && done_t < t) {
                    extern char msr_save_dir[512];
                    extern u8* g_mem;
                    char p[600];
                    snprintf(p, sizeof p, "%s/../mem_%g.bin", msr_save_dir, t);
                    FILE* f = fopen(p, "wb");
                    if (f) { fwrite(g_mem + 0x003E1000u, 1, 0x0005F000u, f); fwrite(g_mem + 0x14000000u, 1, 0x04000000u, f); fclose(f); }   // data+bss at 0, the heap at 0x5F000
                    msr_log("memdump %s", p);
                    done_t = t;
                }
            }
        }
    }
    {   // MSR_POKE="t:addr:value:size,...": write guest memory once at time t (probe cheat tests)
        const char* pk = getenv("MSR_POKE");
        static double last = -1;
        if (pk) {
            char pb[512];
            snprintf(pb, sizeof pb, "%s", pk);
            for (char* tk = strtok(pb, ","); tk; tk = strtok(0, ",")) {
                double t; unsigned a, v, n;
                if (sscanf(tk, "%lf:%x:%x:%u", &t, &a, &v, &n) == 4 && now >= t && last < t) {
                    if (n == 1) wr8(a, (u8)v); else if (n == 2) wr16(a, (u16)v); else wr32(a, v);
                    msr_log("poke %08X = %X (%u bytes) at %.2f s", a, v, n, now);
                }
            }
            last = now;
        }
    }
    if (b != (msr_buttons & 0xFFF)) msr_log("input: buttons %03X at %.2f s", b, now);
    msr_buttons = b;
}

#ifdef MSR_WINDOWS_FRONTEND
void (*msr_hid_poll_hook)(void);
#endif

static void hid_frame(void) {
#ifdef MSR_WINDOWS_FRONTEND
    if (msr_hid_poll_hook) msr_hid_poll_hook();
#endif
    probe_script();
#ifdef MSR_WINDOWS_FRONTEND
    { extern void msr_coop_poll_input(void); msr_coop_poll_input(); }
#endif
    hid_update();
}

int svc_hid(Ipc* q) {
    static int timer;
    if (!timer) { timer = 1; sched_add_timer(16715000, hid_frame); }
    switch (q->cmd) {
    case 0x000A: {  // GetIPCHandles -> shared memory, 5 events (pad 0, pad 1, accel, gyro, debug)
        if (!g_hid_mem) {
            g_hid_mem = k_new(OBJ_MEMBLOCK, "hid:mem");
            k_get(g_hid_mem)->size = 0x1000;
            for (int k = 0; k < 5; k++) g_hid_events[k] = k_new(OBJ_EVENT, "hid:event");
        }
        ipc_set(q, 0, IPC_HDR(0x000A, 1, 7));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, 0x14000000);  // copy handles, six
        ipc_set(q, 3, g_hid_mem);
        for (int k = 0; k < 5; k++) ipc_set(q, 4 + k, g_hid_events[k]);
        msr_receipt("hid: GetIPCHandles -> shared memory %X", g_hid_mem);
        return 1;
    }
    case 0x0011: case 0x0012: case 0x0013: case 0x0014: {  // sensors on/off
        static const char* nm[4] = {"accelerometer on", "accelerometer off", "gyroscope on", "gyroscope off"};
        static unsigned n;
        if (n++ < 16) msr_receipt("hid: %s", nm[(q->cmd & 0xFFFF) - 0x11]);
        ipc_reply(q, 0, 0);
        return 1;
    }
    case 0x0015: {  // GetGyroscopeLowRawToDpsCoefficient -> float
        u32 w[1] = {0x41660000u};  // 14.375 raw units a degree a second, the 3DS's own value
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0016: {  // GetGyroscopeLowCalibrateParam -> per axis: zero point, positive and negative unit points (s16)
        // All zeros made the game's hid library divide by (unit - zero) = 0: with the gyroscope on
        // (the binoculars) the view direction was not a number and nothing but the clear colour was
        // drawn. 6700 is about what a 3DS reports.
        u32 w[5] = {0x1A2C0000u, 0x0000E5D4u, 0xE5D41A2Cu, 0x1A2C0000u, 0x0000E5D4u};
        ipc_reply(q, w, 5);
        return 1;
    }
    case 0x0017: {  // GetSoundVolume -> full
        u32 w[1] = {0x3F};
        ipc_reply(q, w, 1);
        return 1;
    }
    }
    return 0;
}

// ---- GSP: the interrupt relay queue and GX commands ------------------------------------------
// Shared memory layout (3dbrew "GSP Shared Memory"): interrupt queues at 0x40 * thread index,
// framebuffer info at 0x200, GX command rings at 0x800 + 0x200 * thread index.
enum { IRQ_PSC0, IRQ_PSC1, IRQ_VBLANK_TOP, IRQ_VBLANK_BOTTOM, IRQ_PPF, IRQ_P3D, IRQ_DMA };

static u32 gsp_shared(void) {
    KObject* o = g_gsp_mem ? k_get(g_gsp_mem) : 0;
    return o ? o->addr : 0;
}

// ---- the right eye ------------------------------------------------------------------------------
// SM3DL draws the top screen twice every frame (left eye, transfer, right eye, transfer, bottom
// screen, transfer) even with the 3D slider at 0; only the left image is shown. After a transfer
// into a left-eye framebuffer, when last time the next transfer went to a right-eye framebuffer,
// draws (pica_cmd.c reads msr_eye_skip) and fills are skipped until that right-eye transfer,
// which is skipped too. Anything else first ends the skipping and turns it off until it is seen
// to hold again. MSR_EYESKIP=0 (probe) or msr_eye_skip_on = 0 turns it off.
int msr_eye_skip, msr_eye_skip_on = 1;
// The game's own right-eye pass left out (generate.py 0x1CF49C): nothing of it is built, so the
// skipping above finds nothing to do. Probe: MSR_NO_RIGHT_EYE=1.
int msr_no_right_eye;
unsigned msr_eye_skipped, msr_eye_broken;
static u32 g_top_left[4], g_top_right[4];
static int g_nleft, g_nright, g_after_left, g_right_follows;
static int eye_in(u32 a, const u32* set, int n) { for (int k = 0; k < n; k++) if (set[k] == a) return 1; return 0; }
static void eye_note_shown(u32 left, u32 right) {
    if (left && !eye_in(left, g_top_left, g_nleft) && g_nleft < 4) g_top_left[g_nleft++] = left;
    if (right && right != left && !eye_in(right, g_top_right, g_nright) && g_nright < 4) g_top_right[g_nright++] = right;
}
// Before a display transfer to dst: 1 when it is the right-eye transfer being skipped.
static int eye_transfer(u32 dst) {
    int skip = 0;
    if (msr_eye_skip) {
        msr_eye_skip = 0;
        if (eye_in(dst, g_top_right, g_nright)) { msr_eye_skipped++; skip = 1; }
        else { g_right_follows = 0; msr_eye_broken++; }
    }
    if (eye_in(dst, g_top_left, g_nleft)) {
        g_after_left = 1;
        if (g_right_follows && msr_eye_skip_on) msr_eye_skip = 1;
    } else {
        if (eye_in(dst, g_top_right, g_nright) && g_after_left) g_right_follows = 1;
        g_after_left = 0;
    }
    return skip;
}

static void gsp_interrupt(int id) {
    u32 qa = gsp_shared();
    if (!qa || !g_gsp_event) return;
    u32 index = rd8(qa), count = rd8(qa + 1);
    if (count >= 0x34) {   // full: the error flag, the interrupt is lost, but the event still
        static int told;   // fires so the game's handler drains the queue (a missed wake hung SM3DL)
        if (!told++) msr_receipt("gsp: interrupt queue full (interrupt %d lost)", id);
        wr8(qa + 2, 1);
        sched_wake(g_gsp_event);
        return;
    }
    wr8(qa + 0xC + (index + count) % 0x34, (u8)id);
    wr8(qa + 1, (u8)(count + 1));
    sched_wake(g_gsp_event);
}

unsigned msr_gx_counts[8];
unsigned long long msr_gx_ns, msr_gx_ns_ready0, msr_gx_ns_ready1;

unsigned gx_stat[4];
// MSR_GXTRACE=N: every GX command and draw of top-screen pictures N and N+1 goes to the receipt.
int msr_gx_trace(void) {
    static int start = -2;
    if (start == -2) { const char* e = getenv("MSR_GXTRACE"); start = e ? atoi(e) : -1; }
    extern unsigned msr_top_swaps(void);
    return start >= 0 && msr_top_swaps() >= (unsigned)start && msr_top_swaps() < (unsigned)start + 2;
}   // DMA, fills, display transfers, texture copies

void gx_execute(u32 id, u32* d);
typedef struct { u32 left, right, stride, format; unsigned swaps; } MsrFramebuffer;
extern MsrFramebuffer msr_fb[2];
// Called after the display transfer of a top-screen picture (left eye) and its in-between frame:
// between two frames. The Switch renderer applies an automatic resolution change there.
void (*msr_frame_boundary_hook)(void);
static void gx_command(u32 entry) {
    u32 id = rd32(entry) & 0xFF, d[7];
    for (int k = 0; k < 7; k++) d[k] = rd32(entry + 4 + 4 * k);
    { void interp_join(void); interp_join(); }   // an in-between picture being drawn on its own thread: the PICA state and the renderer are its until it is done
    msr_capture_gx(id, d);
    int top_left = id == 0x03 && eye_in(d[1], g_top_left, g_nleft);
    int other_out = id == 0x03 && !top_left && !(d[1] >= 0x1F000000u && d[1] < 0x1F600000u)
                    ? (eye_in(d[1], g_top_right, g_nright) ? 1 : 2) : 0;
    { void interp_gx(u32 id, const u32* d, int top_left, int other_out); interp_gx(id, d, top_left, other_out); }
    int sched_others_ready(void);
    int r0 = sched_others_ready();
    unsigned long long t0 = msr_now_ns();
    gx_execute(id, d);
    {   // meter: the GX thread's time in commands, and how much of it another game thread could have run
        unsigned long long dt = msr_now_ns() - t0;
        msr_gx_ns += dt;
        if (r0) msr_gx_ns_ready0 += dt;
        if (sched_others_ready()) msr_gx_ns_ready1 += dt;
    }
    { void interp_gx_done(u32 id, const u32* d, int top_left, int other_out); interp_gx_done(id, d, top_left, other_out); }
    if (top_left && msr_frame_boundary_hook) msr_frame_boundary_hook();
}

// A captured frame's GX command (gpu/capture.c msr_replay): as gx_command, with the screens told
// apart by the transfer's size (the capture holds no framebuffer history), so the in-between
// picture of a capture's two frames can be made and looked at on the PC.
void msr_replay_gx(u32 id, u32* d) {
    int fcram = id == 0x03 && !(d[1] >= 0x1F000000u && d[1] < 0x1F600000u);
    int top_left = fcram && (d[3] & 0xFFFF) == 240 && (d[3] >> 16) == 400;
    int other_out = fcram && !top_left ? 2 : 0;
    if (top_left) msr_fb[0].left = d[1];
    { void interp_gx(u32 id, const u32* d, int top_left, int other_out); interp_gx(id, d, top_left, other_out); }
    gx_execute(id, d);
    if (top_left) {
        extern char msr_frames_dir[512];
        void pica_write_screen_png(const char* path, u32 left_v, u32 stride, u32 format, int screen);
        static unsigned n;
        char path[700];
        snprintf(path, sizeof path, "%s/top_%u.png", msr_frames_dir, ++n);
        pica_write_screen_png(path, d[1], msr_fb[0].stride, msr_fb[0].format, 0);
    }
    { void interp_gx_done(u32 id, const u32* d, int top_left, int other_out); interp_gx_done(id, d, top_left, other_out); }
}

// A VRAM to VRAM copy outside the game's own commands: right eye reuse making the right eye real.
static void eye_copy(u32 src, u32 dst, u32 n) {
    u32 dd[3] = {src, dst, n};
    if (pica_gx_hook && pica_gx_hook(0, dd)) return;
    if (pica_sync_hook) pica_sync_hook(src, n);
    memmove(g_mem + dst, g_mem + src, n);
    if (pica_invalidate_hook) pica_invalidate_hook(dst, n);
}

static u64 tmix(u64 h, u32 v) { for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x100000001B3ull; } return h; }

// One GX command (also replayed from a frame capture by the probe).
void gx_execute(u32 id, u32* d) {
    { static int set; if (!set) { set = 1; eye_reuse_copier(eye_copy); } }
    if (id < 8) msr_gx_counts[id]++;
    switch (id) {
    case 0x00:  // RequestDma(source, destination, size)
        gx_stat[0]++;
        { u32 rr[2] = {d[0], d[0] + d[2]}, ww[2] = {d[1], d[1] + d[2]};
          fp_op(FP_DMA, ((u64)d[0] << 32) ^ d[1], rr, 1, ww, 1, 1); }   // always runs: the game's own data
        eye_before_read(d[0], d[0] + d[2]);
        eye_written(d[1], d[1] + d[2], (d[0] >= 0x1F000000u && d[0] < 0x1F600000u) ? tmix(eye_token_of(d[0], d[0] + d[2]), d[2]) : 0);
        if (!(pica_gx_hook && pica_gx_hook(0, d))) {   // the GPU renderer may do it on its side
            if (pica_sync_hook) pica_sync_hook(d[0], d[2]);
            if (d[2] && d[0] && d[1]) memmove(g_mem + d[1], g_mem + d[0], d[2]);
            if (pica_invalidate_hook) pica_invalidate_hook(d[1], d[2]);
        }
        msr_log("gx: dma %08X -> %08X size %X", d[0], d[1], d[2]);
#ifndef __SWITCH__
        { static int dw = -1; if (dw < 0) dw = getenv("MSR_DMA_STACK") != 0;   // probe: who uploads to VRAM
          if (dw && d[1] >= 0x1F000000u && d[1] < 0x1F600000u) {
            void guest_stack_walk_pub(u32 sp, u32* out, int n);
            Cpu* cc = sched_current_cpu(); u32 st[10] = {0};
            if (cc) guest_stack_walk_pub(cc->r[13], st, 10);
            msr_log("gx:   dma stack %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X", st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7], st[8], st[9]);
          } }
#endif
        gsp_interrupt(IRQ_DMA);
        break;
    case 0x01:  // ProcessCommandList(address, size, flags)
        msr_log("gx: command list %08X size %X", d[0], d[1]);
#ifndef __SWITCH__
        { static int cw = -1; if (cw < 0) cw = getenv("MSR_CL_STACK") != 0;   // probe: who submits each command list
          if (cw) {
            void guest_stack_walk_pub(u32 sp, u32* out, int n);
            Cpu* cc = sched_current_cpu(); u32 st[16] = {0};
            if (cc) guest_stack_walk_pub(cc->r[13], st, 16);
            char ln[200]; int o = 0; for (int k = 0; k < 16; k++) o += snprintf(ln + o, sizeof ln - o, " %08X", st[k]);
            msr_receipt("clstack: list %08X size %X eye_skip %d lr %08X:%s", d[0], d[1], msr_eye_skip, cc ? cc->r[14] : 0, ln);
          } }
        { extern u64 sched_now_ns(void); } if (getenv("MSR_CLDUMP") && (d[1] == (u32)strtoul(getenv("MSR_CLDUMP"), 0, 16) || (getenv("MSR_CLDUMP")[0] == 'a' && sched_now_ns() / 1000000000ull >= 30))) { static int n; char nm[32]; snprintf(nm, sizeof nm, "cl_%d.bin", n++); FILE* f = fopen(nm, "wb"); if (f) { fwrite(g_mem + d[0], 1, d[1], f); fclose(f); } }
#endif
        { MSR_PERF_BEGIN(PERF_LIST); pica_run_list(d[0], d[1]); MSR_PERF_END(PERF_LIST); }
        gsp_interrupt(IRQ_P3D);
        break;
    case 0x02:  // MemoryFill(start0, value0, end0, start1, value1, end1, control)
        gx_stat[1]++;
        for (int b = 0; b < 2; b++) {
            u32 start = d[b * 3], value = d[b * 3 + 1], end = d[b * 3 + 2];
            if (!start || end <= start) continue;
            if (msr_eye_skip) { gsp_interrupt(b ? IRQ_PSC1 : IRQ_PSC0); continue; }   // the right eye's clear
            { u32 ww[2] = {start, end};
              int run = fp_op(FP_FILL, ((u64)start << 32) ^ end, 0, 0, ww, 1, 1);
              eye_written(start, end, run ? tmix(tmix(tmix(0xF111u, value), (d[6] >> (16 * b + 8)) & 3), end - start) : 0);
              if (!run) { gsp_interrupt(b ? IRQ_PSC1 : IRQ_PSC0); continue; } }
            if (pica_gx_hook) {
                u32 a[4] = {start, end, value, (d[6] >> (16 * b + 8)) & 3};
                if (pica_gx_hook(2, a)) { gsp_interrupt(b ? IRQ_PSC1 : IRQ_PSC0); continue; }
            }
            if (pica_fill_hook) pica_fill_hook(start, end, value, (d[6] >> (16 * b + 8)) & 3);
            u32 ctl = d[6] >> (16 * b), width = (ctl >> 8) & 3;   // bit 8: 24 bit, bit 9: 32 bit, neither: 16
            if (width == 0) for (u32 a = start; a + 2 <= end; a += 2) wr16(a, (u16)value);
            else if (width & 2) for (u32 a = start; a + 4 <= end; a += 4) wr32(a, value);
            else for (u32 a = start; a + 3 <= end; a += 3) { wr8(a, (u8)value); wr8(a + 1, (u8)(value >> 8)); wr8(a + 2, (u8)(value >> 16)); }
            { msr_log("gx: fill %08X..%08X with %08X (width %u)", start, end, value, width); if (msr_gx_trace()) msr_receipt("trace: fill %08X..%08X with %08X (width %u)", start, end, value, width); }
            gsp_interrupt(b ? IRQ_PSC1 : IRQ_PSC0);
        }
        break;
    case 0x03:  // DisplayTransfer(input, output, input size, output size, flags)
        gx_stat[2]++;
        if (eye_transfer(d[1])) { gsp_interrupt(IRQ_PPF); break; }
        { msr_log("gx: display transfer %08X -> %08X (%08X %08X flags %08X)", d[0], d[1], d[2], d[3], d[4]); if (msr_gx_trace()) msr_receipt("trace: display transfer %08X -> %08X (%08X %08X flags %08X)", d[0], d[1], d[2], d[3], d[4]); }
        {
            static const u32 bpp[8] = {4, 3, 2, 2, 2, 4, 4, 4};
            u32 fi = (d[4] >> 8) & 7, fo = (d[4] >> 12) & 7, down = (d[4] >> 24) & 3;
            u32 ow = (d[3] & 0xFFFF) / (down ? 2 : 1), oh = (d[3] >> 16) / (down == 2 ? 2 : 1);
            u32 rr[2] = {d[0], d[0] + (d[2] & 0xFFFF) * (d[2] >> 16) * bpp[fi]}, ww[2] = {d[1], d[1] + ow * oh * bpp[fo]};
            eye_note_transfer(d[0], d[1], rr[1] - rr[0]);
            int run = fp_op(FP_TRANSFER, ((u64)d[0] << 32) ^ d[1] ^ ((u64)d[4] << 16), rr, 1, ww, 1, 1);
            if (run) eye_before_read(rr[0], rr[1]);
            eye_written(ww[0], ww[1], run ? tmix(tmix(tmix(tmix(eye_token_of(rr[0], rr[1]), d[2]), d[3]), d[4]), 3) : 0);
            if (!run) { gsp_interrupt(IRQ_PPF); break; }
        }
        if (pica_gx_hook && pica_gx_hook(3, d)) { gsp_interrupt(IRQ_PPF); break; }
        if (pica_sync_hook) pica_sync_hook(d[0], (d[2] & 0xFFFF) * (d[2] >> 16) * 4);
        { MSR_PERF_BEGIN(PERF_TRANSFER); pica_display_transfer(d[0], d[1], d[2], d[3], d[4]); MSR_PERF_END(PERF_TRANSFER); }
        if (pica_invalidate_hook) pica_invalidate_hook(d[1], (d[3] & 0xFFFF) * (d[3] >> 16) * 4);
        gsp_interrupt(IRQ_PPF);
        break;
    case 0x04:  // TextureCopy(input, output, size, input gap, output gap, flags)
        gx_stat[3]++;
        { msr_log("gx: texture copy %08X -> %08X size %X gaps %08X %08X flags %08X", d[0], d[1], d[2], d[3], d[4], d[5]); if (msr_gx_trace()) msr_receipt("trace: texture copy %08X -> %08X size %X gaps %08X %08X flags %08X", d[0], d[1], d[2], d[3], d[4], d[5]); }
        {
            u32 iw = (d[3] & 0xFFFF) * 16, ig = (d[3] >> 16) * 16, ow = (d[4] & 0xFFFF) * 16, og = (d[4] >> 16) * 16;
            u32 in_span = iw ? d[2] + d[2] / iw * ig : d[2], out_span = ow ? d[2] + d[2] / ow * og : d[2];
            u32 rr[2] = {d[0], d[0] + in_span}, ww[2] = {d[1], d[1] + out_span};
            int run = fp_op(FP_COPY, ((u64)d[0] << 32) ^ d[1] ^ ((u64)d[2] << 8), rr, 1, ww, 1, ig == 0 && og == 0);
            if (run) eye_before_read(rr[0], rr[1]);
            eye_written(ww[0], ww[1], run ? tmix(tmix(tmix(tmix(tmix(eye_token_of(rr[0], rr[1]), d[2]), d[3]), d[4]), d[5]), 4) : 0);
            if (!run) { gsp_interrupt(IRQ_PPF); break; }
            if (pica_gx_hook && pica_gx_hook(4, d)) { gsp_interrupt(IRQ_PPF); break; }
            if (pica_sync_hook) pica_sync_hook(d[0], in_span);
            { MSR_PERF_BEGIN(PERF_TEXCOPY); pica_texture_copy(d[0], d[1], d[2], d[3], d[4], d[5]); MSR_PERF_END(PERF_TEXCOPY); }
            if (pica_invalidate_hook) pica_invalidate_hook(d[1], out_span);
        }
        gsp_interrupt(IRQ_PPF);
        break;
    case 0x05:  // FlushCacheRegions
        break;
    default:
        msr_log("gx: unknown command %02X", id);
    }
}

static void gx_run_queue(void) {
    u32 base = gsp_shared();
    if (!base) return;
    u32 ring = base + 0x800;   // thread index 0
    for (;;) {
        u32 ctl = rd32(ring), index = ctl & 0xFF, count = (ctl >> 8) & 0xFF;
        if (!count) break;
        u32 entry = ring + 0x20 + (index % 15) * 0x20;
        wr32(ring, (ctl & 0xFFFF0000u) | ((index + 1) % 15) | ((count - 1) << 8));
        gx_command(entry);
    }
}

// The screens refresh at about 60 Hz: both vblank interrupts once a frame.
// Framebuffer info for client 0 at shared memory 0x200 + 0x40 * screen: byte 0 the buffer index,
// byte 1 "dirty"; two 0x1C-byte entries from +4 (active, left address, right address, stride,
// format, select, attribute). A game queues a swap by writing an entry and setting dirty; the GSP
// takes it at the next vblank and clears dirty. The renderer will read msr_fb[].
MsrFramebuffer msr_fb[2];
unsigned msr_top_swaps(void) { return msr_fb[0].swaps; }
unsigned msr_bottom_swaps(void) { return msr_fb[1].swaps; }

unsigned msr_top_new;   // top-screen latches that show a different framebuffer: the game's own frame rate
// Called after a VBlank latched a new picture on either screen (main_nx.c: present it now).
void (*msr_shown_hook)(void);
static void gsp_latch_framebuffers(void) {
    u32 base = gsp_shared();
    if (!base) return;
    unsigned before = msr_fb[0].swaps + msr_fb[1].swaps;
    for (int screen = 0; screen < 2; screen++) {
        u32 rec = base + 0x200 + 0x40 * screen;
        u32 hdr = rd32(rec);
        if (!(hdr & 0xFF00)) continue;
        u32 e = rec + 4 + 0x1C * (hdr & 1);
        {   // every new address a screen is given (a buffer swap between known buffers is not new)
            static u32 known[2][8], nk[2];
            u32 a = rd32(e + 4);
            int k = 0;
            while (k < (int)nk[screen] && known[screen][k] != a) k++;
            if (k == (int)nk[screen]) {
                if (nk[screen] < 8) known[screen][nk[screen]++] = a;
                msr_log("gsp: screen %d framebuffer %08X (new; entry %u, header %08X, format %X, stride %u)",
                        screen, a, hdr & 1, hdr, rd32(e + 16), rd32(e + 12));
            }
        }
        msr_fb[screen].left = rd32(e + 4);
        msr_fb[screen].right = rd32(e + 8);
        if (screen == 0) {
            eye_note_shown(msr_fb[0].left, msr_fb[0].right);
            u32 lv = pica_vaddr(msr_fb[0].left), rv = pica_vaddr(msr_fb[0].right);
            eye_note_framebuffers(lv ? lv : msr_fb[0].left, rv ? rv : msr_fb[0].right);
        }
        msr_fb[screen].stride = rd32(e + 12);
        msr_fb[screen].format = rd32(e + 16);
        { static int sl = -1; static unsigned nlog; if (sl < 0) sl = getenv("MSR_SWAPLOG") ? atoi(getenv("MSR_SWAPLOG")) : 0;
          if (sl && sched_now_ns() / 1000000000ull >= (u64)sl && nlog < 60) { nlog++;
              msr_log("swaplog: %.3f screen %d left %08X right %08X hdr %08X", sched_now_ns() / 1e9, screen, rd32(e + 4), rd32(e + 8), hdr); } }
        { static u32 last_left; if (screen == 0 && msr_fb[0].left != last_left) { last_left = msr_fb[0].left; msr_top_new++; } }
#ifdef __SWITCH__
        if (screen == 0) msr_coop_hud_publish();
#endif
        if (msr_fb[screen].swaps++ < 4)
            msr_log("gsp: screen %d shows %08X (stride %u, format %X)", screen, msr_fb[screen].left,
                    msr_fb[screen].stride, msr_fb[screen].format);
        wr8(rec + 1, 0);
        if (screen == 0) { void interp_latched(u32 fb); interp_latched(msr_fb[0].left); }
        pica_frame_shown(screen, msr_fb[screen].left, msr_fb[screen].stride, msr_fb[screen].format);
        if (pica_latch_hook) pica_latch_hook(screen);
        if (screen == 0) msr_capture_latch();
        {
            // what the Switch shows: the left image of each screen, in every buffer the game has
            // shown it in (games double-buffer, so the next picture goes to the one not shown now)
            static u32 seen[2][4], nseen[2];
            u32 a = msr_fb[screen].left, v = pica_vaddr(a), bytes;
            if (v) a = v;
            bytes = (screen ? 320u : 400u) * (msr_fb[screen].stride ? msr_fb[screen].stride : 240 * 3);
            int known = 0;
            for (u32 k = 0; k < nseen[screen]; k++) if (seen[screen][k] == a) known = 1;
            if (!known && a && nseen[screen] < 4) seen[screen][nseen[screen]++] = a;
            if (screen == 0) {
                u32 out[16];
                unsigned n = 0;
                for (int sc = 0; sc < 2; sc++)
                    for (u32 k = 0; k < nseen[sc]; k++) {
                        u32 b = (sc ? 320u : 400u) * (msr_fb[sc].stride ? msr_fb[sc].stride : 240 * 3);
                        out[2 * n] = seen[sc][k];
                        out[2 * n + 1] = seen[sc][k] + b;
                        n++;
                    }
                fp_frame_end(out, n);
                eye_frame_end();
            }
            (void)bytes;
        }
    }
    if (msr_shown_hook && msr_fb[0].swaps + msr_fb[1].swaps != before) msr_shown_hook();
}

// The shared page's clock (3dbrew "Configuration Memory", 0x1FF81000): two DATETIME blocks at
// 0x20 and 0x40, the selector at 0x00 naming the current one; each holds milliseconds since
// 1900-01-01 and the system tick it was taken at. The kernel refreshes it about once a second.
// The shared page's date and time (ms since 1900-01-01, local time), tick and tick rate. Written
// once before the game starts (boot.c) too: SM3DL reads it at boot to set its own clock (with 0
// there its base came out 100 years off). With the wrong rate and base every file's creation date
// (record +0x28, Unix seconds, F_002912F4) was garbage, and the file select labelled the saved file
// "New Game" on every start. On the Switch the date is the console's local time; the probe keeps
// a fixed date so its runs repeat.
static u64 clock_base_ms(void) {
    static u64 base;
    if (base) return base;
    base = 3971548800000ull;   // 2025-11-08 00:00 in ms since 1900
#ifdef __SWITCH__
    u64 msr_nx_local_ms1900(void);   // switch/main_nx.c: the console's local time, or 0
    u64 nx = msr_nx_local_ms1900();
    if (nx) base = nx;
#endif
    return base;
}
void msr_shared_page_clock(void) {
    static u32 sel;
    u64 now_ms = sched_now_ns() / 1000000ull;
    u64 base_ms = clock_base_ms();
    u64 tick = sched_now_ns() / 1000 * 268111856ull / 1000000;
    sel ^= 1;
    u32 blk = 0x1FF81020u + 0x20 * sel;
    wr32(blk, (u32)(base_ms + now_ms)); wr32(blk + 4, (u32)((base_ms + now_ms) >> 32));
    wr32(blk + 8, (u32)tick); wr32(blk + 12, (u32)(tick >> 32));
    // +0x10 the tick rate the game divides by (nn::fnd::DateTime::GetNow at 0x1077B8: ms per tick as
    // 1000 << 32 / rate), as a 3DS has it; it was 0xFFFFFFFF (-1), so every date came out wrong.
    // +0x18: the clock's adjustment, none.
    wr32(blk + 16, 268111856u); wr32(blk + 20, 0);
    wr32(blk + 24, 0); wr32(blk + 28, 0);
    wr32(0x1FF81000u, sel);
}

unsigned msr_vb_n, msr_vb_late;   // VBlanks as delivered to the game (wall clock), for the pacing report
double msr_vb_sum, msr_vb_sq;
long long msr_vb_phase_err;   // summed distance from the wanted place after the display's refresh
volatile unsigned long long msr_display_vsync_ns;   // main_nx.c: the display's last refresh (0: none)
static void gsp_vblank(void);
// When the next VBlank comes, on msr_now_ns's clock (gpu/interp.c).
u64 msr_next_vblank_ns(void) {
    u64 sched_timer_next(void (*fn)(void));
    u64 t = sched_timer_next(gsp_vblank);
    if (!t) return 0;
    extern u64 sched_now_ns(void);
    return msr_now_ns() + (t > sched_now_ns() ? t - sched_now_ns() : 0);
}
#ifdef MSR_WINDOWS_FRONTEND
void (*msr_vblank_wait_hook)(void);
#endif

static void gsp_vblank(void) {
#ifdef MSR_WINDOWS_FRONTEND
    if (msr_vblank_wait_hook) msr_vblank_wait_hook();
#endif
    static unsigned n;
    {
        static unsigned long long prev;
        unsigned long long t = msr_now_ns();
        if (prev) {
            double ms = (t - prev) / 1e6;
            msr_vb_n++; msr_vb_sum += ms; msr_vb_sq += ms * ms;
            if (ms > 22.0) msr_vb_late++;
        }
        prev = t;
        // The VBlank lock (Switch): when main_nx.c reports the display's refreshes, VBlanks come at
        // the display's rate and a set time after its refresh, so each picture reaches the next
        // refresh the same way (at 59.83 Hz against 60 the two drifted, and every few seconds the
        // pictures came out early and late in turn). A slow loop: an eighth of the error a VBlank.
        extern volatile unsigned long long msr_display_vsync_ns;
        unsigned long long vs = msr_display_vsync_ns;
        if (vs && t >= vs && t - vs < 1000000000ull) {
            const long long frame = 16666667, want = 3000000;   // 3 ms after the refresh
            long long err = (long long)((t - vs) % (unsigned long long)frame) - want;
            if (err > frame / 2) err -= frame;
            if (err < -frame / 2) err += frame;
            long long d = -err / 8;
            if (d > 1000000) d = 1000000;
            if (d < -1000000) d = -1000000;
            void sched_timer_tune(void (*fn)(void), u64 period_ns, long long delta_ns);
            sched_timer_tune(gsp_vblank, (u64)frame, d);
            msr_vb_phase_err += err < 0 ? -err : err;
        }
    }
    if (n++ % 60 == 0) msr_shared_page_clock();
    gsp_latch_framebuffers();
    gsp_interrupt(IRQ_VBLANK_TOP);
    gsp_interrupt(IRQ_VBLANK_BOTTOM);
}

int svc_gsp(Ipc* q) {
    static int timer;
    if (!timer) { timer = 1; sched_add_timer(16715000, gsp_vblank); }   // 59.83 Hz
    switch (q->cmd) {
    case 0x000C:  // TriggerCmdReqQueue
        gx_run_queue();
        ipc_reply(q, 0, 0);
        return 1;
    case 0x0013: {  // RegisterInterruptRelayQueue(flags, event) -> thread index, shared memory
        g_gsp_event = ipc_get(q, 3);
        if (!g_gsp_mem) {
            g_gsp_mem = k_new(OBJ_MEMBLOCK, "gsp:mem");
            k_get(g_gsp_mem)->size = 0x1000;
        }
        ipc_set(q, 0, IPC_HDR(0x0013, 2, 2));
        ipc_set(q, 1, g_gsp_registered ? 0 : 0x2A07);  // first registration says so
        ipc_set(q, 2, 0);   // thread index
        ipc_set(q, 3, 0);   // copy handles, one
        ipc_set(q, 4, g_gsp_mem);
        g_gsp_registered = 1;
        msr_receipt("gsp: RegisterInterruptRelayQueue (event %X) -> shared memory %X", g_gsp_event, g_gsp_mem);
        return 1;
    }
    case 0x0016: case 0x0017: case 0x0014:  // AcquireRight / ReleaseRight / Unregister...
    case 0x0001: case 0x0002: case 0x0003:  // WriteHWRegs (and masked, repeat)
    case 0x0005: case 0x0008: case 0x0009: case 0x0007:  // SetBufferSwap, cache ops
    case 0x000B: case 0x001C: case 0x001E: case 0x001F:
        msr_log("gsp: cmd %04X acknowledged (no GPU yet)", q->cmd);
        ipc_reply(q, 0, 0);
        return 1;
    }
    return 0;
}
