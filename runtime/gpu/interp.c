// SM3DL-nx: in-between frames for 60 pictures a second from the game's 30.
//
// SM3DL steps its world a fixed amount per frame and waits 2 VBlanks per frame (F_001CEE48, the
// interval at [this+0x5C]); at 1 VBlank its world runs at double speed. So the game keeps its 30
// and the port draws a picture halfway between two of its frames: the commands of frame B's top
// screen are run a second time with each draw's float uniforms (object and camera matrices,
// skinning, colours) set halfway between their values in frame A and in frame B. The geometry is
// real; only the transforms are blended.
//
// Window: the GX commands after the last display transfer into guest memory that is not the top
// screen's left image (the bottom screen's or the right eye's) up to the transfer into the top
// left image. Its PICA state at the start is kept, and every draw's float uniforms with a
// signature (program entry, vertex and index buffers, count, first texture, colour target).
// Matching: each of B's draws takes the draw of A with the same signature and the closest
// uniforms, within a short window of its own place (match_sets).
//
// Replay, right after B's top-left transfer: the PICA state goes back to the window's start, B's
// commands run again, uploads (DMA) are skipped (VRAM still holds them), fills, copies and
// transfers within VRAM run again, writes to guest memory outside VRAM are skipped, and the final
// transfer goes to the in-between picture (interp_out_hook: the Switch's GPU slot; the probe
// writes a PNG). VRAM is left as the replay made it: the next frame clears and redraws what it
// uses. Then the live PICA state comes back.
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "msr_log.h"
#include "msr_mem.h"
#include "pica.h"

#define VRAM_BASE 0x1F000000u
#define VRAM_SIZE (6u << 20)
#define MAX_SNAP 2048
#define MAX_OPS 512
#define WINDOW 48

typedef struct { u64 sig, sig2, sig3, prog; u32 used[3], own[3], dir[3]; int one, world, batch, vol; u32 verts; Vec4 f[96]; unsigned char ok[96]; } Snap;   // ok: per register, the components that count in a distance (match_sets)
typedef struct { Snap* s; unsigned n; } SnapSet;
typedef struct { u32 id, d[7]; } GxOp;
typedef struct { u32 left, right, stride, format; unsigned swaps; } Fb;   // hle_hid_gsp.c MsrFramebuffer
extern Fb msr_fb[2];

int interp_off;                // test switches (probe MSR_INTERP_OFF, a sum): 1 rotations as rotations, 2 slides, 4 the looser pairings, 8 batch slot shifts, 16 far particles by their speed, 32 world sprites without depth testing, 2048 a shadow's two passes blended apart (match_sets)
volatile int interp_on = -1;   // MSR_INTERP=1 (probe); the port menu's 60 fps (Switch)
int interp_replaying;          // pica_cmd.c: draws skip the frame plan and right-eye machinery
int interp_cur_turned;         // this replayed draw is one whose rotation turned far (test switch 16384 leaves it out)
int interp_draw_index = -1;    // the draw's index in its window (dk_pica.c keeps its data by it), or -1
unsigned interp_win_id, interp_replay_win;   // the window being recorded; the one being replayed
static unsigned g_set_win[3];
float interp_t = 0.5f;
// Three sets: the window being recorded (g_rec), the last complete one (g_last), and while an
// in-between picture waits to be drawn, its A and B (g_pa, g_pb), which may be g_last's.
static SnapSet g_set[3];
static int g_rec, g_last = -1;
static GxOp g_ops[MAX_OPS];
static unsigned g_nops;
static int g_win_ok;
static Pica* g_start_pica;     // the window's PICA state at its start
static float (*g_start_lut)[256][2];
// the picture waiting to be drawn (Switch: in the game's idle time, before B is shown)
static int g_pending, g_pa = -1, g_pb = -1, g_pend_after_bottom;
static GxOp g_pend_ops[MAX_OPS];
static unsigned g_pend_nops;
static u32 g_pend_fb;
static Pica* g_pend_pica;
static float (*g_pend_lut)[256][2];
static unsigned long long g_cost_ns = 4000000;   // the replay's recent cost (estimate)
unsigned interp_dropped, interp_cuts;
int interp_defer;   // 1: draw it in the game's idle time (os/sched.c); SM3DL submits right after a VBlank, so 0
static unsigned g_replay_k;
static int* g_match;
static unsigned char* g_turn;   // per B draw: a rotation of its turned far (match_sets)
static Vec4 g_saved_f[96];
static int g_swapped;
unsigned interp_frames, interp_draws, interp_matched, interp_skipped, interp_flat;
void (*interp_new_hook)(u32 addr);      // the game drew a new picture into that top buffer (Switch)
void (*interp_out_hook)(const u32* d);   // the final transfer of the replay (Switch); 0: probe PNG

static int vram(u32 a, u32 n) { return a >= VRAM_BASE && n <= VRAM_SIZE && a - VRAM_BASE <= VRAM_SIZE - n; }
static u64 fnv(u64 h, u32 v) { for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x100000001B3ull; } return h; }
static u64 draw_sig(void) {
    const u32* r = g_pica.reg;
    u64 h = 0xCBF29CE484222325ull;
    h = fnv(h, r[0x2BA]); h = fnv(h, r[0x200]); h = fnv(h, r[0x203]); h = fnv(h, r[0x227]);
    h = fnv(h, r[0x228]); h = fnv(h, r[0x22A]); h = fnv(h, r[0x85]); h = fnv(h, r[0x11D]);
    return h;
}

// The float uniforms the vertex shader can read from its entry point (bit per register; all from a
// register on when it is read with an address register). Leftovers from earlier draws in the others
// would make a draw look moved when only what was drawn before it changed.
static int g_direct_only;   // vs_used for pica_vs_reads: registers read without an address register
static void mark(u32* m, unsigned reg, unsigned rel) {
    if (reg < 32) return;
    unsigned i = reg - 32;
    if (i >= 96) return;
    if (rel && g_direct_only) return;
    if (rel) { for (unsigned k = i; k < 96; k++) m[k >> 5] |= 1u << (k & 31); }
    else m[i >> 5] |= 1u << (i & 31);
}
static void vs_used(u32* m) {
    static u64 keys[2][64];
    static u32 masks[2][64][3];
    static unsigned nks[2], nexts[2];
    u64 (*kk) = keys[g_direct_only]; u32 (*mm)[3] = masks[g_direct_only];
    unsigned* nkp = &nks[g_direct_only]; unsigned* nxp = &nexts[g_direct_only];
#define keys kk
#define masks mm
#define nk (*nkp)
#define next (*nxp)
    u64 key = pica_vs_key();
    for (unsigned k = 0; k < nk; k++) if (keys[k] == key) { memcpy(m, masks[k], 12); return; }
    m[0] = m[1] = m[2] = 0;
    static unsigned char seen[4096];
    static unsigned short work[4096];
    memset(seen, 0, sizeof seen);
    unsigned nw = 0;
    work[nw++] = g_pica.reg[0x2BA] & 0xFFF;
    const u32* code = g_pica.vs.program;
    int steps = 0;
    while (nw && steps < 20000) {
        unsigned pc = work[--nw];
        while (pc < 4096 && !seen[pc] && steps++ < 20000) {
            seen[pc] = 1;
            u32 w = code[pc], op = w >> 26;
            if (op >= 0x30) {
                int madi = op < 0x38;
                unsigned rel = (w >> 22) & 3;
                mark(m, madi ? (w >> 12) & 0x1F : (w >> 10) & 0x7F, madi ? 0 : rel);
                mark(m, madi ? (w >> 5) & 0x7F : (w >> 5) & 0x1F, madi ? rel : 0);
            } else if (op < 0x20 || op == 0x2E || op == 0x2F) {
                int inv = op >= 0x18 && op <= 0x1B;
                unsigned rel = (w >> 19) & 3;
                mark(m, inv ? (w >> 14) & 0x1F : (w >> 12) & 0x7F, inv ? 0 : rel);
                mark(m, inv ? (w >> 7) & 0x7F : (w >> 7) & 0x1F, inv ? rel : 0);
            } else if (op == 0x22) break;   // END
            else if (op >= 0x24 && op <= 0x28) { if (nw < 4096) work[nw++] = (w >> 10) & 0xFFF; }   // calls and ifs: the other part too
            else if (op == 0x2C || op == 0x2D) { if (nw < 4096) work[nw++] = (w >> 10) & 0xFFF; }   // jumps
            pc++;
        }
    }
    if (nk < 64) nk++;
    keys[next] = key; memcpy(masks[next], m, 12); next = (next + 1) % 64;
#undef keys
#undef masks
#undef nk
#undef next
}
// Whether the current vertex program reads float uniform c<reg> directly (widescreen: pica_cmd.c).
int pica_vs_reads_any(unsigned reg) { u32 m[3]; vs_used(m); return reg < 96 && ((m[reg >> 5] >> (reg & 31)) & 1); }
int pica_vs_reads(unsigned reg) {
    u32 m[3];
    g_direct_only = 1; vs_used(m); g_direct_only = 0;
    return reg < 96 && ((m[reg >> 5] >> (reg & 31)) & 1);
}

int interp_enabled(void) {
    if (interp_on < 0) { interp_on = getenv("MSR_INTERP") ? 1 : 0; if (getenv("MSR_INTERP_OFF")) interp_off = atoi(getenv("MSR_INTERP_OFF")); if (getenv("MSR_INTERP_T")) interp_t = (float)atof(getenv("MSR_INTERP_T")); }
    return interp_on;
}

static void window_start(void) {
    if (!g_start_pica) { g_start_pica = (Pica*)malloc(sizeof(Pica)); g_start_lut = malloc(sizeof pica_lut); }
    memcpy(g_start_pica, &g_pica, sizeof(Pica));
    memcpy(g_start_lut, pica_lut, sizeof pica_lut);
    g_set[g_rec].n = 0;
    g_set_win[g_rec] = ++interp_win_id;
    { extern u32 pica_vs_written[3]; pica_vs_written[0] = pica_vs_written[1] = pica_vs_written[2] = 0; }
    g_nops = 0;
    g_win_ok = 1;
}

static int turned(const Snap* a, const Snap* b, unsigned char* mask);
static int rot3(const Vec4* m, float* s2);
// three rows whose columns are square to each other, each of its own length (a rotation times a
// size along each axis): the columns made of length one, and their lengths
static int colrot3(const Vec4* m, float c[3][3], float len[3]) {
    const float* r0 = &m[0].x; const float* r1 = &m[1].x; const float* r2 = &m[2].x;
    for (int k = 0; k < 3; k++) {
        c[k][0] = r0[k]; c[k][1] = r1[k]; c[k][2] = r2[k];
        float l = sqrtf(c[k][0] * c[k][0] + c[k][1] * c[k][1] + c[k][2] * c[k][2]);
        if (!(l > 1e-3f) || l - l != 0 || l > 1e6f) return 0;
        len[k] = l; c[k][0] /= l; c[k][1] /= l; c[k][2] /= l;
    }
    for (int k = 0; k < 3; k++) { int j = (k + 1) % 3; if (fabsf(c[k][0] * c[j][0] + c[k][1] * c[j][1] + c[k][2] * c[j][2]) > 0.03f) return 0; }
    return 1;
}
static float snap_dist(const Snap* a, const Snap* b);
static int g_replay_cap;       // the probe is replaying a capture
static unsigned char* g_part;   // per B draw: paired with a draw of another size, blend only what both read
static unsigned g_hud_from;   // B's draws from this one on are the interface (match_sets)
unsigned interp_jumps;         // registers left as in B because a small value jumped
unsigned interp_pic_stat[4];    // in-between pictures: fine, mostly unpaired, equal to their frame
unsigned interp_reads_made;     // draws whose shader was run to see what it reads
unsigned interp_vol_sure;       // shadow passes paired by object (match_sets)
unsigned interp_vol_loose, interp_vol_apart;      // shadow passes left as in B: no partner near and sure enough (match_sets)
unsigned interp_ord_paired;     // draws paired by their place among the draws of their signature
unsigned interp_far_paired;     // draws paired although far: nothing else they could be
unsigned interp_part_same, interp_part_moved;   // particles that went far: the same one by its speed; found in another slot
unsigned interp_slides;        // small values that stepped a tenth or more and were blended
unsigned interp_rot_blends;    // rotations blended as rotations (they had turned 15 degrees or more)
// test (burst.txt on the Switch): which registers each rule took, with an example (A's row, B's row)
int interp_stats;
// test (burst.txt "T N 1" on the Switch): while a burst is recorded, every draw of the in-between
// pictures with what its registers were in A, in B and became, in interp_draws.txt of the run folder
volatile int interp_wrap_event;
int interp_drawlog; static u8* g_ilog; static size_t g_ilog_n, g_ilog_cap; static char g_ilog_path[300];
void interp_drawlog_open(const char* path) { if (!g_ilog) { g_ilog_cap = 48u << 20; g_ilog = malloc(g_ilog_cap); snprintf(g_ilog_path, sizeof g_ilog_path, "%s", path); } }
static void ilog_put(const void* p, size_t n) { if (g_ilog && g_ilog_n + n <= g_ilog_cap) { memcpy(g_ilog + g_ilog_n, p, n); g_ilog_n += n; } }
// ring mode (interp_drawlog 2, the flash catcher): the last 15 in-between pictures' draws are kept
static void ilog_ring_picture(void) {
    static u32 last = ~0u; static size_t pstart[32]; static unsigned pn;
    if (interp_frames == last) return;
    last = interp_frames; pstart[pn++ & 31] = g_ilog_n;
    if (g_ilog_n > (30u << 20) && pn > 16) {
        size_t cut = pstart[(pn - 15) & 31];
        if (cut && cut < g_ilog_n) { memmove(g_ilog, g_ilog + cut, g_ilog_n - cut); g_ilog_n -= cut; for (int i = 0; i < 32; i++) pstart[i] = pstart[i] >= cut ? pstart[i] - cut : 0; }
    }
}
void interp_drawlog_flush(void) { if (!g_ilog) return; FILE* f = fopen(g_ilog_path, "ab"); if (f) { u32 h[4] = { 0x474F4C49, 3, 0, interp_frames }; fwrite(g_ilog, 1, g_ilog_n, f); fwrite(h, 1, sizeof h, f); fclose(f); } g_ilog_n = 0; }
void interp_drawlog_note(const char* what, int n) {   // a record of kind 2: a burst picture asked (n), or kind 3 and the file written: the burst's end
    if (!g_ilog) return;
    u32 h[4] = { 0x474F4C49, what[6] == 'e' ? 3u : 2u, (u32)n, interp_frames }; ilog_put(h, sizeof h);
    if (what[6] == 'e') { FILE* f = fopen(g_ilog_path, "ab"); if (f) { fwrite(g_ilog, 1, g_ilog_n, f); fclose(f); } g_ilog_n = 0; }
}
#define ILOG(...) msr_log(__VA_ARGS__)
unsigned interp_jump_reg[3][96];
float interp_jump_ex[3][96][8];
#define JUMPLOG(rl) do { if (interp_stats && ((g_set[g_pb].s[k].own[i >> 5] >> (i & 31)) & 1) && !interp_jump_reg[rl][i]++) { memcpy(interp_jump_ex[rl][i], x, 16); memcpy(interp_jump_ex[rl][i] + 4, o, 16); } } while (0)
int interp_jump_on = 1;        // test switch (dbg 32768 turns it off)
// Called by pica_cmd.c before each draw (indexed or not).
void interp_draw_pre(void) {
    if (interp_on <= 0) return;
    interp_draw_index = -1;
    if (interp_replaying) {
        unsigned k = g_replay_k++;
        interp_draws++;
        interp_draw_index = (int)k;
        interp_cur_turned = g_turn && k < g_set[g_pb].n && g_turn[k];
        {   // MSR_INTERP_DRAWS (probe): what becomes of each draw of the in-between picture
            static int on = -1, at = -1;   // MSR_INTERP_DRAWS=N: only the Nth in-between picture (1: all)
            if (on < 0) { on = getenv("MSR_INTERP_DRAWS") != 0; if (on) { at = atoi(getenv("MSR_INTERP_DRAWS")); if (at <= 1) at = -1; } }
            if ((on && (at < 0 || (int)interp_frames + 1 == at)) ) {
                int m = g_match && k < g_set[g_pb].n ? g_match[k] : -9;
                const u32* r = g_pica.reg;
                ILOG("idraw %u: match %d depth %u hud %d verts %u entry %X tex %08X %ux%u blend %08X target %08X world %d one %d part %d averts %u texparam %08X %08X", k, m, r[0x107] & 1, k >= g_hud_from, r[0x228], r[0x2BA] & 0xFFFF,
                        r[0x85] << 3, r[0x82] >> 16, r[0x82] & 0x7FF, r[0x101], r[0x11D] << 3, k < g_set[g_pb].n ? g_set[g_pb].s[k].world : -1, k < g_set[g_pb].n ? g_set[g_pb].s[k].one : -1,
                        m >= 0 && g_part ? g_part[k] : 0, m >= 0 ? g_set[g_pa].s[m].verts : 0, r[0x83], r[0x93]);
                if (m < 0 && k < g_set[g_pb].n) {   // why: the draws of A with its signature, and how far each is
                    char buf[900]; int q = 0; buf[0] = 0; unsigned na = 0;
                    for (unsigned t = 0; t < g_set[g_pa].n && q < 800; t++) if (g_set[g_pa].s[t].sig == g_set[g_pb].s[k].sig) { na++; q += snprintf(buf + q, sizeof buf - q, " A%u %.4f", t, snap_dist(&g_set[g_pa].s[t], &g_set[g_pb].s[k])); }
                    ILOG("idraw %u:  unmatched; %u of A have its signature:%s", k, na, buf);
                    const Snap* b = &g_set[g_pb].s[k];
                    q = 0; buf[0] = 0;
                    for (int i = 0; i < 96 && q < 800; i++) if ((b->used[i >> 5] >> (i & 31)) & 1) q += snprintf(buf + q, sizeof buf - q, " c%d(%.5g %.5g %.5g %.5g)", i, b->f[i].x, b->f[i].y, b->f[i].z, b->f[i].w);
                    ILOG("idraw %u:  reads:%s", k, buf);
                }
                if (m >= 0) {
                    const Snap* a = &g_set[g_pa].s[m]; const Snap* b = &g_set[g_pb].s[k];
                    char buf[1600]; int q = 0; buf[0] = 0;
                    for (int i = 0; i < 96 && q < 1500; i++) {
                        if (!memcmp(&a->f[i], &g_pica.vs.f[i], sizeof(Vec4))) continue;
                        q += snprintf(buf + q, sizeof buf - q, " c%d%s(%.5g %.5g %.5g %.5g>%.5g %.5g %.5g %.5g)", i, ((b->used[i >> 5] >> (i & 31)) & 1) ? "u" : "", a->f[i].x, a->f[i].y, a->f[i].z, a->f[i].w,
                                      g_pica.vs.f[i].x, g_pica.vs.f[i].y, g_pica.vs.f[i].z, g_pica.vs.f[i].w);
                    }
                    ILOG("idraw %u:  %s", k, buf);
                }
            }
        }
        if (!g_match || k >= g_set[g_pb].n || g_match[k] < 0) return;
        {   // test: MSR_INTERP_SKIP=a,b,c,d leaves those draws as in B
            static int sk[4] = {-2, -1, -1, -1};
            if (sk[0] == -2) { sk[0] = -1; if (getenv("MSR_INTERP_SKIP")) sscanf(getenv("MSR_INTERP_SKIP"), "%d,%d,%d,%d", &sk[0], &sk[1], &sk[2], &sk[3]); }
            for (int q = 0; q < 4; q++) if (sk[q] == (int)k) return;
        }
        // without depth testing (the 2D interface: a timer digit is picked by a texture offset that
        // must jump, not slide) the draw stays as in B
        // (only the interface: the draws after the last one made with the world camera. Sprites in
        // the world are drawn without depth testing too: the foam beside W1-3's waterfalls fell 30
        // times a second next to water scrolling 60, user 11-19.)
        if (!(g_pica.reg[0x107] & 1) && (k >= g_hud_from || (interp_off & 32))) { interp_flat++; return; }
        const Snap* a = &g_set[g_pa].s[g_match[k]];
        float t = interp_t;
        memcpy(g_saved_f, g_pica.vs.f, sizeof g_saved_f);
        unsigned char keep[96];   // rows of a rotation that turned far: B's direction, only the place (w) blended
        int tk = g_turn && g_turn[k];
        if (tk) { memset(keep, 0, sizeof keep); turned(a, &g_set[g_pb].s[k], keep); }
        // A small value that jumps (the cell of a sheet of animation pictures picked by a texture
        // offset or a texture matrix's shift: 0.25 to 0.5; a scroll wrapping from 1 to 0) must not
        // slide: halfway it shows parts of two cells (World 1's castle: every flame a square made
        // of four flames' corners, user 11-17). Such a register stays as in B. Rows of a rotation
        // (bones, objects: they do move this much) are left to the blend.
        unsigned char rot[96];
        memset(rot, 0, sizeof rot);
        for (int i = 0; i + 2 < 96; i++) {
            float s2;
            if (rot3(&a->f[i], &s2) || rot3(&g_pica.vs.f[i], &s2)) { rot[i] = rot[i + 1] = rot[i + 2] = 1; i += 2; }
        }
        // Particles are drawn in batches: nine registers each (its place, then life and size,
        // ... its speed in the seventh), and a slot may hold another particle in the next frame.
        // A place that went 60 or more is looked at: the same particle when it went the way its
        // own speed points (W1-3's waterfall foam falls 74 a frame: kept as in B it fell 30 times
        // a second, user 11-19; a torch's flame put in the next torch's slot goes sideways, its
        // speed up); else it stays as in B (far[]).
        // (Taking a partner row by row from any slot of A, in any draw, was tried first: draws
        // that are not particle batches have far rows too, and got other registers' values:
        // "major glitching", user 11-19.)
        unsigned char src[96], far[96];
        for (int i = 0; i < 96; i++) { src[i] = (unsigned char)i; far[i] = 0; }
        // Only in a batch of particles (six vertices each, the particle program at entry 0). In
        // any other draw a row that goes 60 is a matrix's: a shadow volume's is scaled by a
        // hundred and sheared, so no rotation; when a piranha plant swung round, two of its
        // shadow's three rows stayed as in B and one was blended: the shadow sheared and stepped
        // ("shimmering around the plants", "the shadow at 30", user 11-19).
        int batch = g_pica.reg[0x228] % 6 == 0 && g_pica.reg[0x228] <= 96 && (g_pica.reg[0x2BA] & 0xFFFF) == 0;
        // The batch's particles sit one after the other from c8, and when the oldest is gone the
        // rest move up a slot (running dust, a plant's puff of smoke: every particle kept as in B,
        // so they moved 30 times a second; user 11-19). The shift of whole slots that leaves the
        // particles nearest to where they were is found, and each takes its partner from there;
        // one without a partner (new) stays as in B.
        if (batch && interp_jump_on && !(interp_off & 8)) {
            int n = (int)(g_pica.reg[0x228] / 6), na = (int)(a->verts / 6);
            if (n > 9) n = 9;
            if (na > 9) na = 9;
            float cost[5]; int cnt[5], eq[5];   // by shift: how far the particles went, and how many kept their third row (which picture they show) exactly
            for (int q = 0; q < 5; q++) {
                int sh = q - 2; cost[q] = 0; cnt[q] = 0; eq[q] = 0;
                for (int j = 0; j < n; j++) {
                    if (j + sh < 0 || j + sh >= na) continue;
                    const float* y = &g_pica.vs.f[8 + 9 * j].x; const float* x = &a->f[8 + 9 * (j + sh)].x;
                    float e = fabsf(y[0] - x[0]) + fabsf(y[1] - x[1]) + fabsf(y[2] - x[2]);
                    if (e - e != 0) continue;
                    cost[q] += e; cnt[q]++;
                    if (!memcmp(&g_pica.vs.f[10 + 9 * j], &a->f[10 + 9 * (j + sh)], sizeof(Vec4))) eq[q]++;
                }
                if (cnt[q]) cost[q] /= (float)cnt[q];
            }
            int bq = 2;
            for (int q = 0; q < 5; q++) if (q != 2 && eq[q] >= 2 && eq[q] > eq[2] && eq[q] * 2 > cnt[q] && (bq == 2 || eq[q] > eq[bq])) bq = q;
            if (bq == 2) for (int q = 0; q < 5; q++) if (q != 2 && cnt[q] >= 2 && cnt[2] && eq[q] * cnt[2] >= eq[2] * cnt[q] && cost[q] * (eq[q] >= eq[2] ? 2 : 8) < cost[2] && (bq == 2 || cost[q] < cost[bq])) bq = q;
            if (bq != 2) {
                int sh = bq - 2;
                interp_part_moved++;
                for (int j = 0; j < n; j++)
                    for (int r = 0; r < 9 && 8 + 9 * j + r < 96; r++) {
                        if (j + sh < 0 || j + sh >= na) far[8 + 9 * j + r] = 1;
                        else src[8 + 9 * j + r] = (unsigned char)(8 + 9 * (j + sh) + r);
                    }
            }
        }
        for (int i = 0; i < 96 && interp_jump_on && batch; i++) {
            if (rot[i] || far[i]) continue;
            const float* x = &a->f[src[i]].x; const float* o = &g_pica.vs.f[i].x;
            float dv[3] = {o[0] - x[0], o[1] - x[1], o[2] - x[2]};
            float d3 = fabsf(dv[0]) > fabsf(dv[1]) ? fabsf(dv[0]) : fabsf(dv[1]);
            if (fabsf(dv[2]) > d3) d3 = fabsf(dv[2]);
            if (!(d3 >= 60.f)) continue;
            {   // one of the entry's other rows points the way it went (its speed, in whatever unit),
                // and it went no further than twice that
                int same = 0;
                float ld = sqrtf(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]);
                // (only a particle's place:
                // the register before the first particle, c5, went 1970 "the way"
                // of the first particle's place and was blended, in the intro's light streaks)
                for (int r = 1; r < 9 && i + r < 96 && !same && i >= 8 && (i - 8) % 9 == 0; r++) {
                    const float* v = &a->f[src[i + r]].x;
                    float lv = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    if (!(lv > 1e-3f) || lv - lv != 0 || ld > 2 * lv) continue;
                    if (fabsf(dv[0] * v[0] + dv[1] * v[1] + dv[2] * v[2]) >= 0.9f * ld * lv) same = 1;   // (either way: the foam's row is the way it came from, to stretch the sprite)
                }
                if (same && !(interp_off & 16)) { interp_part_same++; continue; }
            }
            far[i] = 1;
            {   // a particle's second row holds a stray value in x (anything: 0, 1, 3809.6) beside its
                // life and sizes: one component far, the others near: only that one is left as in B
                int nfar = 0, near = 1;
                for (int c = 0; c < 3; c++) { float e = fabsf(dv[c]); if (e >= 60.f) nfar++; else if (e > 0.1f * (fabsf(o[c]) + 1.f)) near = 0; }
                if (nfar == 1 && near) far[i] = 2;
            }
        }
        // A particle whose place stays as in B is another particle than A's in that slot: all of
        // its entry stays (its size and stretch were blended with the other's: the intro's light
        // streaks changed shape for one picture every 21 frames).
        if (batch) for (int i = 8; i + 8 < 96; i += 9) if (far[i] == 1) for (int r = 1; r < 9; r++) far[i + r] = 1;
        int part = g_part && g_part[k];
        for (int i = 0; i < 96; i++) {
            const float* x = &a->f[src[i]].x;
            float* o = &g_pica.vs.f[i].x;
            if (part && !((a->used[src[i] >> 5] >> (src[i] & 31)) & 1)) continue;
            if (far[i] == 1 && batch && i >= 8 && (i - 8) % 9) continue;   // a row of a particle that stays as in B
            if (interp_jump_on)
                {   // a texture shift that started over after any whole number of pictures (the row
                    // (0 1 0 t) or (1 0 0 t), t from 4.97 back to 0): the rule below only knows a
                    // wrap of one, and a larger one was blended as a plain number (t 2.48: W1-3's
                    // waterfall shifted by half its picture for one picture every 5 s, user 11-20).
                    // It goes on through the wrap.
                    float e = o[3] - x[3], n = roundf(e);
                    int unit = 1;
                    // (Any size along its one axis: the falls' third layer is (0 3 0 t), t from 2.95
                    // back to 0 every 2 s with the other two. It was blended to 1.47 while those went
                    // through: the falls' picture half off for one picture, caught on the console by
                    // the flash catcher, user 11-21.)
                    { int nz = 0; for (int c = 0; c < 3; c++) { if (x[c] != o[c]) unit = 0; if (x[c] != 0.f) nz++; } if (nz != 1) unit = 0; }
                    // (W1-3's waterfall, the sheet in its middle: t goes down a hundredth a frame and
                    // starts over one and a half higher every 150 frames; its picture looks the same
                    // half a picture on. Blended as a plain number it stood three quarters off for
                    // one picture: "the middle of the waterfall flashes every 5 seconds", user
                    // 11-20. A whole number first, then a half; any other step this large has no
                    // halfway and stays as in B.)
                    // (Also when the row stands with two others as a rotation, as the waterfall's does:
                    // those were passed by here. Then only small values: an object's place row looks
                    // the same, and moves.)
                    if (unit && (fabsf(x[3]) >= 16.f || fabsf(o[3]) >= 16.f)) unit = 0;   // (in any row now: a sized object's place row looks the same)
                    if (unit && fabsf(e) >= 1.2f && fabsf(e) < 64.f && fabsf(e - roundf(e * 2.f) * 0.5f) < 0.12f) interp_wrap_event = 1;   // test: burst.txt's third number 2 records a burst from here
                    if (unit && !(interp_off & 2) && fabsf(e) > 0.5f && fabsf(e) < 64.f) {
                        int wrap = 1;
                        if (fabsf(e - n) >= 0.25f) { n = roundf(e * 2.f) * 0.5f; if (fabsf(e - n) >= 0.12f) wrap = 0; }
                        if (wrap) { interp_slides++; JUMPLOG(2); o[3] = o[3] - (e - n) * (1.f - t); continue; }
                        if (!rot[i]) { interp_jumps++; JUMPLOG(1); continue; }
                    }
                }
            if (!rot[i] && interp_jump_on) {
                float big = 0, d = 0;
                for (int c = 0; c < 4; c++) {
                    float u = fabsf(x[c]), v = fabsf(o[c]), e = fabsf(o[c] - x[c]);
                    if (u > big) big = u;
                    if (v > big) big = v;
                    if (e > d) d = e;
                }
                if (big <= 2.5f && d >= 0.1f) {
                    // a cell of a sheet: every step a whole number of sixteenths or of thirds
                    int cell = 1;
                    for (int c = 0; c < 4; c++) { float e = (o[c] - x[c]) * 48.f; if (fabsf(e - roundf(e)) > 0.01f) cell = 0; }
                    if (cell || (interp_off & 2)) { interp_jumps++; JUMPLOG(0); { static int on = -1; if (on < 0) on = getenv("MSR_INTERP_DRAWS") != 0; if (on) ILOG("idraw %u:  cell row c%d kept (%.5g %.5g %.5g %.5g > %.5g %.5g %.5g %.5g)", k, i, x[0], x[1], x[2], x[3], o[0], o[1], o[2], o[3]); } continue; }
                    // else something that slides: a scrolling texture's shift (a waterfall's edge
                    // went a tenth of its picture a frame, and stepped 30 times a second beside the
                    // 60 of the water in the middle: W1-3's goal, user 11-19), a colour, a 2D turn.
                    // Blended; a shift that wrapped (1 to 0) goes on through the wrap; any other
                    // step over a half stays as in B.
                    interp_slides++; JUMPLOG(2);
                    for (int c = 0; c < 4; c++) {
                        float y = o[c], e = y - x[c];
                        if ((x[c] != 0 && fabsf(x[c]) < 1e-30f) || (y != 0 && fabsf(y) < 1e-30f)) continue;
                        if (fabsf(e) > 0.5f) { if (fabsf(fabsf(e) - 1.f) >= 0.25f) continue; e += e > 0 ? -1.f : 1.f; o[c] = y - e * (1.f - t); }
                        else o[c] = x[c] + e * t;
                    }
                    continue;
                }
                if (far[i] == 2) {   // one stray component (far[] above): the others blended
                    for (int c = 0; c < 4; c++) {
                        float y = o[c];
                        if (c < 3 && fabsf(y - x[c]) >= 60.f) continue;
                        if ((x[c] != 0 && fabsf(x[c]) < 1e-30f) || (y != 0 && fabsf(y) < 1e-30f)) continue;
                        o[c] = x[c] + (y - x[c]) * t;
                    }
                    continue;
                }
                if (far[i]) { interp_jumps++; JUMPLOG(1); { static int on = -1; if (on < 0) on = getenv("MSR_INTERP_DRAWS") != 0; if (on) ILOG("idraw %u:  far row c%d kept (%.5g %.5g %.5g %.5g > %.5g %.5g %.5g %.5g)", k, i, x[0], x[1], x[2], x[3], o[0], o[1], o[2], o[3]); } continue; }
            }
            for (int c = 0; c < 4; c++) {
                float y = o[c];
                // integers kept as bit patterns (a light's kind, counts): denormal floats; B's stays
                if ((x[c] != 0 && fabsf(x[c]) < 1e-30f) || (y != 0 && fabsf(y) < 1e-30f)) continue;
                o[c] = x[c] + (y - x[c]) * t;
            }
        }
        // A rotation is blended as one: its rows blended and made square and of the right length
        // again. Blended as plain numbers a matrix that turned shrank halfway (by a seventh at 60
        // degrees) and collapsed near 180, so anything that had turned 60 degrees kept B's
        // rotation: coins and other spinning things turned 30 times a second while they moved 60
        // (user, 11-19). Past 140 degrees B's rotation still stays (a butterfly's wing going from
        // up to down has no halfway).
        // (A particle taken from another slot keeps B's fourth value in its place row: a register
        // number, which went 14 > 18.5 in the intro's light streaks when a streak was added: the
        // streaks drawn as thin lines for one picture every 21 frames.)
        // (And in any batch: 0 > 14 as a block's hit flash got its second particle, the title demo:
        // a pale stretched rectangle for one picture. The registers before the first particle
        // stay as well when the number of particles changed: c4 went 0 0 > 0.25 4 there.)
        if (batch) {
            for (int i = 8; i < 96; i += 9) g_pica.vs.f[i].w = g_saved_f[i].w;
            if (a->verts != g_pica.reg[0x228]) for (int i = 4; i < 8; i++) g_pica.vs.f[i] = g_saved_f[i];
        }
        for (int i = 0; i + 2 < 96; i++) {
            if (!rot[i]) continue;
            // (A's rows from where the main blend took them; rows A's draw did not read, in a batch
            // that grew, are leftovers: the new streak's texture matrix was turned towards one.)
            if (src[i + 1] != src[i] + 1 || src[i + 2] != src[i] + 2 || far[i] || far[i + 1] || far[i + 2]) { i += 2; continue; }
            if (part && (!((a->used[src[i] >> 5] >> (src[i] & 31)) & 1) || !((a->used[src[i + 1] >> 5] >> (src[i + 1] & 31)) & 1) || !((a->used[src[i + 2] >> 5] >> (src[i + 2] & 31)) & 1))) { i += 2; continue; }
            const Vec4* ra = &a->f[src[i]]; const Vec4* rb = &g_saved_f[i];
            float sa, sb;
            if (rot3(ra, &sa) && rot3(rb, &sb) && fabsf(sa - sb) <= 0.2f * sa) {
                float md = 1;
                for (int k = 0; k < 3; k++) { float dd = (ra[k].x * rb[k].x + ra[k].y * rb[k].y + ra[k].z * rb[k].z) / sqrtf(sa * sb); if (dd < md) md = dd; }
                if (md < 0.966f && !(interp_off & 1)) {
                    Vec4* ro = &g_pica.vs.f[i];
                    if (md > -0.766f) {
                        float m[3][3], len[3];
                        for (int k = 0; k < 3; k++) {
                            const float* u = &ra[k].x; const float* v = &rb[k].x;
                            float lu = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]), lv = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                            len[k] = lu + (lv - lu) * t;
                            for (int c = 0; c < 3; c++) m[k][c] = u[c] + (v[c] - u[c]) * t;
                        }
                        // rows 0 and 1 made square to each other evenly, row 2 from them with B's handedness
                        float l0 = sqrtf(m[0][0] * m[0][0] + m[0][1] * m[0][1] + m[0][2] * m[0][2]), l1 = sqrtf(m[1][0] * m[1][0] + m[1][1] * m[1][1] + m[1][2] * m[1][2]);
                        if (l0 > 1e-6f && l1 > 1e-6f) {
                            float e0[3], e1[3], h[3], g[3], e2[3];
                            for (int c = 0; c < 3; c++) { e0[c] = m[0][c] / l0; e1[c] = m[1][c] / l1; }
                            for (int c = 0; c < 3; c++) { h[c] = e0[c] + e1[c]; g[c] = e0[c] - e1[c]; }
                            float lh = sqrtf(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]), lg = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
                            if (lh > 1e-6f && lg > 1e-6f) {
                                for (int c = 0; c < 3; c++) { h[c] /= lh; g[c] /= lg; }
                                for (int c = 0; c < 3; c++) { e0[c] = (h[c] + g[c]) * 0.70710678f; e1[c] = (h[c] - g[c]) * 0.70710678f; }
                                e2[0] = e0[1] * e1[2] - e0[2] * e1[1]; e2[1] = e0[2] * e1[0] - e0[0] * e1[2]; e2[2] = e0[0] * e1[1] - e0[1] * e1[0];
                                float hb = (rb[0].y * rb[1].z - rb[0].z * rb[1].y) * rb[2].x + (rb[0].z * rb[1].x - rb[0].x * rb[1].z) * rb[2].y + (rb[0].x * rb[1].y - rb[0].y * rb[1].x) * rb[2].z;
                                if (hb < 0) { e2[0] = -e2[0]; e2[1] = -e2[1]; e2[2] = -e2[2]; }
                                for (int c = 0; c < 3; c++) { (&ro[0].x)[c] = e0[c] * len[0]; (&ro[1].x)[c] = e1[c] * len[1]; (&ro[2].x)[c] = e2[c] * len[2]; }
                                for (int k = 0; k < 3; k++) ro[k].w = ra[k].w + (rb[k].w - ra[k].w) * t;
                                interp_rot_blends++;
                            }
                        }
                    } else {
                        for (int k = 0; k < 3; k++) { ro[k].x = rb[k].x; ro[k].y = rb[k].y; ro[k].z = rb[k].z; }
                    }
                }
            }
            i += 2;
        }
        // The same for a rotation with a size of its own along each axis (the columns square to
        // each other, of three lengths: the shadow volume under a piranha plant's head, 30 by 270
        // by 100). Its rows are not a rotation's, so it was blended as plain numbers, and when
        // the head snapped round (118 degrees in a frame) the volume collapsed halfway: the head's
        // shadow gone for one picture, a few times a second (W1-3, user 11-20).
        for (int i = 0; i + 2 < 96 && !(interp_off & 1); i++) {
            if (rot[i] || rot[i + 1] || rot[i + 2]) continue;
            if (src[i + 1] != src[i] + 1 || src[i + 2] != src[i] + 2 || far[i] || far[i + 1] || far[i + 2]) continue;
            if (part && (!((a->used[src[i] >> 5] >> (src[i] & 31)) & 1) || !((a->used[src[i + 1] >> 5] >> (src[i + 1] & 31)) & 1) || !((a->used[src[i + 2] >> 5] >> (src[i + 2] & 31)) & 1))) continue;
            const Vec4* ra = &a->f[src[i]]; const Vec4* rb = &g_saved_f[i];
            float ca[3][3], cb[3][3], la[3], lb[3];
            if (!colrot3(ra, ca, la) || !colrot3(rb, cb, lb)) continue;
            int same = 1; float md = 1;
            for (int k = 0; k < 3; k++) {
                if (fabsf(la[k] - lb[k]) > 0.2f * la[k]) same = 0;
                float dd = ca[k][0] * cb[k][0] + ca[k][1] * cb[k][1] + ca[k][2] * cb[k][2];
                if (dd < md) md = dd;
            }
            if (!same || md >= 0.966f) continue;
            Vec4* ro = &g_pica.vs.f[i];
            if (md > -0.766f) {
                float e0[3], e1[3], e2[3], h[3], g[3];
                for (int c = 0; c < 3; c++) { e0[c] = ca[0][c] + (cb[0][c] - ca[0][c]) * t; e1[c] = ca[1][c] + (cb[1][c] - ca[1][c]) * t; }
                float l0 = sqrtf(e0[0] * e0[0] + e0[1] * e0[1] + e0[2] * e0[2]), l1 = sqrtf(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
                if (!(l0 > 1e-6f) || !(l1 > 1e-6f)) continue;
                for (int c = 0; c < 3; c++) { e0[c] /= l0; e1[c] /= l1; h[c] = e0[c] + e1[c]; g[c] = e0[c] - e1[c]; }
                float lh = sqrtf(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]), lg = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
                if (!(lh > 1e-6f) || !(lg > 1e-6f)) continue;
                for (int c = 0; c < 3; c++) { h[c] /= lh; g[c] /= lg; e0[c] = (h[c] + g[c]) * 0.70710678f; e1[c] = (h[c] - g[c]) * 0.70710678f; }
                e2[0] = e0[1] * e1[2] - e0[2] * e1[1]; e2[1] = e0[2] * e1[0] - e0[0] * e1[2]; e2[2] = e0[0] * e1[1] - e0[1] * e1[0];
                float hb = (cb[0][1] * cb[1][2] - cb[0][2] * cb[1][1]) * cb[2][0] + (cb[0][2] * cb[1][0] - cb[0][0] * cb[1][2]) * cb[2][1] + (cb[0][0] * cb[1][1] - cb[0][1] * cb[1][0]) * cb[2][2];
                if (hb < 0) { e2[0] = -e2[0]; e2[1] = -e2[1]; e2[2] = -e2[2]; }
                float s0 = la[0] + (lb[0] - la[0]) * t, s1 = la[1] + (lb[1] - la[1]) * t, s2 = la[2] + (lb[2] - la[2]) * t;
                for (int r = 0; r < 3; r++) { ro[r].x = e0[r] * s0; ro[r].y = e1[r] * s1; ro[r].z = e2[r] * s2; }
                interp_rot_blends++;
            } else {
                for (int r = 0; r < 3; r++) { ro[r].x = rb[r].x; ro[r].y = rb[r].y; ro[r].z = rb[r].z; }
            }
            i += 2;
        }
        g_swapped = 1;
        interp_matched++;
        {   // MSR_INTERP_OUT=picture,draw (probe): what the draw's registers became
            static int op = -2, od = -1;
            if (op == -2) { op = -1; if (getenv("MSR_INTERP_OUT")) sscanf(getenv("MSR_INTERP_OUT"), "%d,%d", &op, &od); }
            if (interp_drawlog && g_ilog) {   // kind 1: a draw: header, then src, far, rot, A's rows (by src), B's rows, the rows it became
                const u32* r = g_pica.reg;
                u32 h[12] = { 0x474F4C49, 1, interp_frames, k, (u32)g_match[k], r[0x105], r[0x107], r[0x228], r[0x2BA] & 0xFFFF, r[0x101], (u32)(g_part ? g_part[k] : 0), a->verts };
                if (interp_drawlog == 2) ilog_ring_picture();
                ilog_put(h, sizeof h); ilog_put(src, 96 * sizeof src[0]); ilog_put(far, 96 * sizeof far[0]); ilog_put(rot, 96 * sizeof rot[0]);
                for (int i = 0; i < 96; i++) ilog_put(&a->f[src[i]], sizeof(Vec4));
                ilog_put(g_saved_f, 96 * sizeof(Vec4)); ilog_put(g_pica.vs.f, 96 * sizeof(Vec4));
                ilog_put(a->used, sizeof a->used); ilog_put(g_set[g_pb].s[k].used, sizeof a->used);
            }
            if (op >= 0 && (int)interp_frames + 1 == op && (int)k == od)
                for (int i = 0; i < 96; i++) {
                    const Vec4* x = &a->f[src[i]]; const Vec4* y = &g_saved_f[i]; const Vec4* o = &g_pica.vs.f[i];
                    if (!memcmp(x, y, sizeof(Vec4)) && !memcmp(y, o, sizeof(Vec4))) continue;
                    ILOG("iout %u c%d%s%s src c%d far %d rot %d: A(%.5g %.5g %.5g %.5g) B(%.5g %.5g %.5g %.5g) out(%.5g %.5g %.5g %.5g)", k, i, ((g_set[g_pb].s[k].used[i >> 5] >> (i & 31)) & 1) ? "u" : "",
                            ((a->used[i >> 5] >> (i & 31)) & 1) ? "a" : "", src[i], far[i], rot[i], x->x, x->y, x->z, x->w, y->x, y->y, y->z, y->w, o->x, o->y, o->z, o->w);
                }
        }
        {   // MSR_INTERP_D=frame (probe): each draw's match and how far apart its uniforms are
            static int df = -2;
            if (df == -2) df = getenv("MSR_INTERP_D") ? atoi(getenv("MSR_INTERP_D")) : -1;
            if (df >= 0 && (int)interp_frames == df) {
                double sd = 0, sm = 0;
                for (int i = 0; i < 96; i++) { const float* x = &a->f[i].x; const float* y = &g_saved_f[i].x;
                    for (int c = 0; c < 4; c++) if (isfinite(x[c]) && isfinite(y[c])) { sd += fabs(x[c] - y[c]); sm += fabs(y[c]); } }
                msr_log("interpd: draw %u <- %d sig %016llX d %.3f depth %u n %u tex %08X", k, g_match[k], (unsigned long long)g_set[g_pb].s[k].sig,
                        sd / (sm + 1e-9), g_pica.reg[0x107] & 1, g_pica.reg[0x228], g_pica.reg[0x85] << 3);
            }
        }
        {   // MSR_INTERP_LOG=frame (probe): which uniforms each blended draw changes
            static int lf = -2;
            if (lf == -2) lf = getenv("MSR_INTERP_LOG") ? atoi(getenv("MSR_INTERP_LOG")) : -1;
            extern int msr_draw_this_frame;
            if (lf >= 0 && msr_draw_this_frame && interp_frames % (unsigned)(lf ? lf : 1) == 0) {
                char buf[600]; int n = 0; buf[0] = 0;
                for (int i = 0; i < 96 && n < 560; i++)
                    if (memcmp(&a->f[i], &g_saved_f[i], sizeof(Vec4)))
                        n += snprintf(buf + n, sizeof buf - n, " c%d(%.3g,%.3g,%.3g,%.3g>%.3g,%.3g,%.3g,%.3g)", i, a->f[i].x, a->f[i].y, a->f[i].z, a->f[i].w,
                                      g_saved_f[i].x, g_saved_f[i].y, g_saved_f[i].z, g_saved_f[i].w);
                msr_log("interplog: draw %u prog %016llX entry %X target %08X tex %08X n %u:%s", k, (unsigned long long)pica_vs_key(), g_pica.reg[0x2BA] & 0xFFFF,
                        g_pica.reg[0x11D] << 3, g_pica.reg[0x85] << 3, g_pica.reg[0x228], buf);
            }
        }
        return;
    }
    SnapSet* s = &g_set[g_rec];
    if (!s->s) s->s = (Snap*)malloc(sizeof(Snap) * MAX_SNAP);
    if (s->n >= MAX_SNAP) { g_win_ok = 0; return; }
    s->s[s->n].sig = draw_sig();
    s->s[s->n].verts = g_pica.reg[0x228];
    s->s[s->n].batch = g_pica.reg[0x228] % 6 == 0 && g_pica.reg[0x228] <= 96 && (g_pica.reg[0x2BA] & 0xFFFF) == 0;   // particles: six vertices each, the particle program
    s->s[s->n].vol = (g_pica.reg[0x105] & 1) && (g_pica.reg[0x106] & 0x777);   // writes the stencil: a pass of a shadow volume (match_sets)
    {   // the same without the number of vertices: a batch of particles that gained or lost one
        const u32* r = g_pica.reg;
        u64 h = 0xCBF29CE484222325ull;
        h = fnv(h, r[0x2BA]); h = fnv(h, r[0x200]); h = fnv(h, r[0x203]); h = fnv(h, r[0x227]); h = fnv(h, r[0x22A]); h = fnv(h, r[0x85]); h = fnv(h, r[0x11D]);
        s->s[s->n].sig2 = h;
        // and the same draw with another first texture: a face that changes its picture
        h = 0xCBF29CE484222325ull;
        h = fnv(h, r[0x2BA]); h = fnv(h, r[0x200]); h = fnv(h, r[0x203]); h = fnv(h, r[0x227]); h = fnv(h, r[0x228]); h = fnv(h, r[0x22A]); h = fnv(h, r[0x11D]);
        s->s[s->n].sig3 = h;
        // and what any shape of one model shares: the program, its entry and the target
        s->s[s->n].prog = fnv(fnv(pica_vs_key(), r[0x2BA]), r[0x11D]);
    }
    vs_used(s->s[s->n].used);
    {   // and written in this window before the draw: what is left from the last frame's draws (other
        // objects' data in an indexed shader's range) is not this draw's
        extern u32 pica_vs_written[3];
        for (int i = 0; i < 3; i++) s->s[s->n].used[i] &= pica_vs_written[i];
    }
    {   // What the draw's shader really reads. Read off the program alone (vs_used), a shader that
        // reads through an address register (a table of matrices) could read every register from
        // the table's start on, and one with branches everything in both: the game uploads whole
        // tables, with other objects' matrices and particles left in the entries a draw does not
        // use, different from frame to frame. Compared as the draw's own values they made
        // scenery "too different" from itself, so it was not blended while the characters were:
        // the world stepped 30 times a second under them, most when things came into view
        // (W1-3, user 11-19). So the shader is run on a few of the draw's vertices and the
        // registers it reads noted, once per kind of draw.
        void pica_draw_reads(u32* m);
        typedef struct { u64 key; u32 m[3]; } Rd;
        static Rd rd[2048];
        u64 key = fnv(fnv(s->s[s->n].sig ^ pica_vs_key(), g_pica.reg[0x2B0]), 0x51ED) | 1;
        Rd* e = &rd[(key >> 20) & 2047];
        if (e->key != key) { pica_draw_reads(e->m); e->key = key; interp_reads_made++; }
        u32* um = s->s[s->n].used;
        for (int i = 0; i < 3; i++) { um[i] &= e->m[i]; s->s[s->n].own[i] = s->s[s->n].dir[i] = um[i]; }
    }
    { int pica_world_draw(void); s->s[s->n].world = g_replay_cap ? (int)(g_pica.reg[0x107] & 1) : pica_world_draw(); }   // (a capture's replay has no camera: depth-tested draws)
    memcpy(s->s[s->n].f, g_pica.vs.f, sizeof g_pica.vs.f);
    interp_draw_index = (int)s->n;
    s->n++;
}
void interp_draw_post(void) {
    if (g_swapped) { memcpy(g_pica.vs.f, g_saved_f, sizeof g_saved_f); g_swapped = 0; }
}

// How far apart two draws' float uniforms are, relative to their size (finite values only).
// Registers that hold one value for (nearly) every draw of a frame and another in the next (a time
// or flicker value the game sets for all its shaders, World 2-2's c62): left out of the distance,
// or every draw would look moved and the frame a scene change. Set per frame by match_sets.
static unsigned char g_global[96];
static u32 g_global_not[3] = {~0u, ~0u, ~0u};   // the same as a mask: registers that are not frame-wide
static float snap_dist1(const Snap* a, const Snap* b, const u32* ua, const u32* ub);
static float snap_dist(const Snap* a, const Snap* b) {
    float d = snap_dist1(a, b, a->used, b->used);
    if (d <= 0) return d;
    if (memcmp(a->used, a->own, 12) || memcmp(b->used, b->own, 12)) { float o = snap_dist1(a, b, a->own, b->own); if (o < d) d = o; }
    // The only draw of its kind in both frames (a piece of scenery: its own vertex buffer) has no
    // other partner to be mistaken for: it is judged by the registers its shader reads directly
    // (the camera: a cut is still seen). Its table's first entry may be a leftover as well, a
    // particle's place and a stray value of 1e33 (W1-3: a third of the frame's draws unpaired
    // for a few pictures at a time, user 11-19).
    if (d > 0 && a->one && b->one) { float o = snap_dist1(a, b, a->dir, b->dir); if (o < d) d = o; }
    return d;
}
static float snap_dist1(const Snap* a, const Snap* b, const u32* ua, const u32* ub) {
    float sd = 0, sm = 0;
    // only the registers both draws use and that are not frame-wide values: a shader reads 20 to 40
    // of the 96 (g_global_not: match_sets)
    for (int w = 0; w < 3; w++) {
        u32 m = ua[w] & ub[w] & g_global_not[w];
        while (m) {
            int r = w * 32 + __builtin_ctz(m);
            m &= m - 1;
            // only components finite and not stray in both (NaN, infinite, or a stray value: 6e27 beside
            // a particle's life, its batch was "far" from itself and the next batch took its partner);
            // which ones, worked out once a draw (Snap.ok), the sums in the same order as before
            unsigned ok = a->ok[r] & b->ok[r];
            if (!ok) continue;
            const float* x = &a->f[r].x; const float* y = &b->f[r].x;
            for (int c = 0; c < 4; c++)
                if (ok >> c & 1) { sd += fabsf(x[c] - y[c]); sm += fabsf(y[c]); }
        }
    }
    return sd / (sm + 1e-9f);
}
// A rotation that turned far between the two draws: three registers in a row that are the rows of a
// rotation (times a scale) in both draws, the same scale in both, one of them pointing more than
// 60 degrees elsewhere. (Any vector that turned was too wide a rule: animated texture offsets and
// other small values crossing zero took whole pieces of the scenery out of the blend, and the
// picture stuttered and shimmered. User, 11-15.)
unsigned interp_turned;
static int rot3(const Vec4* m, float* s2) {
    float l0 = m[0].x * m[0].x + m[0].y * m[0].y + m[0].z * m[0].z;
    float l1 = m[1].x * m[1].x + m[1].y * m[1].y + m[1].z * m[1].z;
    float l2 = m[2].x * m[2].x + m[2].y * m[2].y + m[2].z * m[2].z;
    if (!(l0 > 1e-4f) || l0 - l0 != 0 || l1 - l1 != 0 || l2 - l2 != 0) return 0;
    if (fabsf(l1 - l0) > 0.1f * l0 || fabsf(l2 - l0) > 0.1f * l0) return 0;
    float d01 = m[0].x * m[1].x + m[0].y * m[1].y + m[0].z * m[1].z;
    float d02 = m[0].x * m[2].x + m[0].y * m[2].y + m[0].z * m[2].z;
    float d12 = m[1].x * m[2].x + m[1].y * m[2].y + m[1].z * m[2].z;
    if (fabsf(d01) > 0.05f * l0 || fabsf(d02) > 0.05f * l0 || fabsf(d12) > 0.05f * l0) return 0;
    *s2 = l0;
    return 1;
}
// mask (or 0): 1 for each register that is a row of a rotation that turned far
static int turned(const Snap* a, const Snap* b, unsigned char* mask) {
    int any = 0;
    for (int r = 0; r + 2 < 96; r++) {
        int ok = 1;
        for (int k = 0; k < 3; k++) if (g_global[r + k] || !(a->used[(r + k) >> 5] & b->used[(r + k) >> 5] & (1u << ((r + k) & 31)))) ok = 0;
        if (!ok) continue;
        float sa, sb;
        if (!rot3(&a->f[r], &sa) || !rot3(&b->f[r], &sb) || fabsf(sa - sb) > 0.2f * sa) continue;
        for (int k = 0; k < 3; k++) {
            const float* x = &a->f[r + k].x; const float* y = &b->f[r + k].x;
            if (x[0] * y[0] + x[1] * y[1] + x[2] * y[2] < 0.5f * sa) {
                if (!mask) return 1;
                mask[r] = mask[r + 1] = mask[r + 2] = 1; any = 1;
                break;
            }
        }
        r += 2;
    }
    return any;
}
// Each B draw takes, of A's next draws with its signature (in order, within WINDOW), the one with
// the closest uniforms; none when even that is far off (a draw new in B among repeated ones would
// otherwise take a neighbour's place and land halfway between two unrelated places).
#define MAX_CAND 4
#define FAR 0.12f
#define VOL_NEAR 0.02f   // shadows this alike blend to the same place whichever takes which (match_sets: W1-1's 78-vertex ones 0.001 to 0.005 apart, another object 0.07 and more)
float interp_far_reg[96];   // per float uniform register, its share of the far draws' distances
unsigned interp_cut_draws, interp_cut_nosig, interp_cut_far, interp_cut_sigfar;   // in frames judged a scene change: draws, no same-signature draw in reach, one too different (and whether one existed anywhere)
static unsigned g_nosig, g_far, g_sigfar;
// Whether two draws are one shadow's two passes: every register both use the same, but for at most
// one colour (c21: every value from 0 to 1 in both).
// (12-08 night: "at most one register apart" took W1-1's row of blocks for twins. Their shadows
// differ only in c25, their place (-150, -50, 50, 550, 1650); when the game drew one more block in
// the second run, a block's second pass followed another block's partner and was drawn halfway
// between two blocks 1,900 apart: black streaks for one picture, caught by the flash catcher,
// run623.)
static int vol_twins(const Snap* x, const Snap* y) {
    int n = 0;
    for (int w = 0; w < 3; w++) {
        u32 m = x->used[w] | y->used[w];
        while (m) {
            int r = w * 32 + __builtin_ctz(m);
            m &= m - 1;
            if (!memcmp(&x->f[r], &y->f[r], sizeof(Vec4))) continue;
            if (++n > 1) return 0;
            const float* u = &x->f[r].x; const float* v = &y->f[r].x;
            for (int c = 0; c < 4; c++) if (!(u[c] >= 0.f && u[c] <= 1.f && v[c] >= 0.f && v[c] <= 1.f)) return 0;
        }
    }
    return 1;
}

static void match_sets(void) {
    g_nosig = g_far = g_sigfar = 0;
    SnapSet* a = &g_set[g_pa]; SnapSet* b = &g_set[g_pb];
    for (int w = 0; w < 2; w++) {   // per draw and register, the components a distance counts (snap_dist1)
        SnapSet* q = w ? b : a;
        for (unsigned k = 0; k < q->n; k++)
            for (int r = 0; r < 96; r++) {
                const float* x = &q->s[k].f[r].x; unsigned m = 0;
                for (int c = 0; c < 4; c++) if (x[c] - x[c] == 0 && !(fabsf(x[c]) > 1e9f)) m |= 1u << c;
                q->s[k].ok[r] = (unsigned char)m;
            }
    }
    for (int r = 0; r < 96; r++) {   // a frame-wide value: the same in 90% of A's draws, and of B's, and A's not B's
        g_global[r] = 0;
        if (a->n < 8 || b->n < 8) continue;
        const Vec4 va = a->s[a->n / 2].f[r], vb = b->s[b->n / 2].f[r];
        if (!memcmp(&va, &vb, sizeof va)) continue;
        unsigned na = 0, nb = 0;
        for (unsigned k = 0; k < a->n; k++) na += !memcmp(&a->s[k].f[r], &va, sizeof va);
        for (unsigned k = 0; k < b->n; k++) nb += !memcmp(&b->s[k].f[r], &vb, sizeof vb);
        g_global[r] = na * 10 >= a->n * 9 && nb * 10 >= b->n * 9;
    }
    for (int w = 0; w < 3; w++) { u32 m = 0; for (int i = 0; i < 32; i++) if (!g_global[w * 32 + i]) m |= 1u << i; g_global_not[w] = m; }
    g_match = (int*)realloc(g_match, sizeof(int) * (b->n ? b->n : 1));
    g_turn = (unsigned char*)realloc(g_turn, b->n ? b->n : 1);
    // Each B draw names the A draw with its signature (within WINDOW places of its own) whose
    // uniforms are closest; an A draw named by several B draws goes to the closest of them, and the
    // others stay as in B. (Taking A's draws in order instead gave a draw new in B, an enemy's
    // shadow or a butterfly coming into view, the partner of a neighbour: it was drawn halfway
    // between two unrelated places, and the neighbour not blended. 1-2's Koopa floor, user 11-15.)
    static int* own; static float* dist; static unsigned cap;
    static int* best_of; static float* second;
    float cand_d[2 * WINDOW + 1];   // the distance of each candidate in the window (nearest search)
    if (cap < a->n + b->n + 1) { cap = a->n + b->n + 1; own = (int*)realloc(own, sizeof(int) * cap); dist = (float*)realloc(dist, sizeof(float) * cap);
                                 best_of = (int*)realloc(best_of, sizeof(int) * cap); second = (float*)realloc(second, sizeof(float) * cap); }
    for (int w = 0; w < 2; w++) {   // the draws that are the only ones with their signature
        SnapSet* q = w ? b : a;
        for (unsigned k = 0; k < q->n; k++) q->s[k].one = 1;
        for (unsigned k = 0; k < q->n; k++) {
            if (!q->s[k].one) continue;
            for (unsigned t = k + 1; t < q->n; t++) if (q->s[t].sig == q->s[k].sig) q->s[t].one = q->s[k].one = 0;
        }
    }
    g_hud_from = 0;
    for (unsigned k = 0; k < b->n; k++) if (b->s[k].world) g_hud_from = k + 1;
    for (unsigned t = 0; t < a->n; t++) own[t] = -1;
    for (unsigned k = 0; k < b->n; k++) {
        g_match[k] = -1;
        int best = -1;
        float bd = 0;
        unsigned t0 = k > WINDOW ? k - WINDOW : 0;
        // the nearest (the first of the nearest) and the second nearest (how sure the nearest is),
        // each candidate measured once (the Special 8 map's sparkles: hundreds of draws of one
        // kind, the matching took 35 ms a frame on the Switch measuring them twice)
        float s2 = -1;
        for (unsigned t = t0; t < a->n && t <= k + WINDOW; t++) {
            if (a->s[t].sig != b->s[k].sig) continue;
            float dd = snap_dist(&a->s[t], &b->s[k]);
            cand_d[t - t0] = dd;
            if (best < 0 || dd < bd) { if (best >= 0 && (s2 < 0 || bd < s2)) s2 = bd; best = (int)t; bd = dd; }
            else if (s2 < 0 || dd < s2) s2 = dd;
        }
        dist[k] = bd;
        best_of[k] = best;
        second[k] = s2;
        // Several draws of one kind that differ too little to tell apart (the intro's three light
        // shafts, one model at three sizes in one place: the nearest of A was another shaft's, so
        // one shaft changed size halfway and one stood still): when A and B have as many of the
        // kind, the one in the same place in their order is taken if it is about as near.
        if (best >= 0 && second[k] >= 0 && bd <= FAR) {
            u64 sg = b->s[k].sig;
            unsigned nb = 0, na = 0, ord = 0; int to = -1;
            for (unsigned j = 0; j < b->n; j++) if (b->s[j].sig == sg) { if (j < k) ord++; nb++; }
            for (unsigned j = 0; j < a->n; j++) if (a->s[j].sig == sg) { if (na == ord) to = (int)j; na++; }
            if (na == nb && to >= 0 && to != best && (unsigned)to >= t0 && (unsigned)to <= k + WINDOW) {
                float dd = cand_d[to - t0];   // (measured above: same signature, in the window)
                if (dd <= FAR && dd <= 2 * bd + 0.005f) { best = to; bd = dd; dist[k] = bd; best_of[k] = best; }
            }
        }
        // A matrix row that turned far between the two frames (a butterfly's wing going from up to
        // down, 1-2's last area) blends to something flat or tiny halfway: the draw vanished in
        // every in-between picture.
        // Such a draw keeps B's rotation
        // and takes only the place halfway (interp_draw_pre): left wholly as in B it stood still
        // for a refresh while the scenery behind it moved on, and anything that spins (coins, spiked
        // balls, flames) juddered against a scrolling picture (user, 11-16).
        g_turn[k] = best >= 0 && bd <= FAR && turned(&a->s[best], &b->s[k], 0);
        if (g_turn[k]) interp_turned++;
        if (best >= 0 && bd <= FAR) {
            int o = own[best];
            if (o < 0 || bd < dist[o]) {
                if (o >= 0) { g_match[o] = -1; g_far++; }   // the earlier claimant: drawn as in B, counted as present
                own[best] = (int)k; g_match[k] = best;
            } else g_far++;
        }
        else if (best >= 0) {
            g_far++;
            // which uniforms make it far: each register's share of the distance
            const float* x = &a->s[best].f[0].x; const float* y = &b->s[k].f[0].x;
            float sm = 0;
            const u32* um = b->s[k].used;
#define USED(i) (!g_global[(i) >> 2] && (um[(i) >> 7] & (1u << (((i) >> 2) & 31))))
            for (int i = 0; i < 96 * 4; i++) if (USED(i) && x[i] - x[i] == 0 && y[i] - y[i] == 0) sm += fabsf(y[i]);
            for (int i = 0; i < 96 * 4; i++) if (USED(i) && x[i] - x[i] == 0 && y[i] - y[i] == 0) interp_far_reg[i / 4] += fabsf(x[i] - y[i]) / (sm + 1e-9f);
#undef USED
        }
        else {
            g_nosig++;
            for (unsigned t = 0; t < a->n; t++) if (a->s[t].sig == b->s[k].sig) { g_sigfar++; break; }
        }
    }
    // A draw that is "too different" from its nearest partner but has no other it could be (the
    // only one of its kind, or the nearest is twice as near as the next) is that object moving
    // fast: a piranha plant's head swinging round to spit, its bones in the model's own space so
    // the turn outweighs everything else (it stood in one pose for two pictures: user, 11-19).
    // Paired too, once most of the frame pairs normally (so not at a camera cut).
    {
        unsigned strict = 0;
        for (unsigned k = 0; k < b->n; k++) strict += g_match[k] >= 0;
        if (interp_off & 4) strict = 0;
        if (b->n >= 8 && strict * 2 >= b->n && !(interp_off & 64))
            for (unsigned k = 0; k < b->n; k++) {
                int t = best_of[k];
                if (g_match[k] >= 0 || t < 0 || own[t] >= 0 || !(dist[k] > FAR)) continue;
                if (second[k] >= 0 && !(dist[k] * 2 < second[k])) continue;
                own[t] = (int)k; g_match[k] = t; interp_far_paired++;
            }
        // And batches of particles: several draws with one signature, their contents changing
        // too much to tell by (eight foam particles each falling 50 to 76 a frame, stray values
        // in their registers: W1-3's waterfalls, whose foam stepped 30 times a second, user
        // 11-19). When A and B have the same number of draws of a signature, a draw still
        // without a partner takes the one in its place in that order, if it is free.
        if (b->n >= 8 && strict * 2 >= b->n && !(interp_off & 128))
            for (unsigned k = 0; k < b->n; k++) {
                if (g_match[k] >= 0 || b->s[k].one) continue;
                u64 sg = b->s[k].sig;
                unsigned nb = 0, na = 0, ord = 0; int t = -1;
                for (unsigned j = 0; j < b->n; j++) if (b->s[j].sig == sg) { if (j < k) ord++; nb++; }
                for (unsigned j = 0; j < a->n; j++) if (a->s[j].sig == sg) { if (na == ord) t = (int)j; na++; }
                if (na != nb) t = k < a->n && a->s[k].sig == sg ? (int)k : -1;   // (a batch came or went elsewhere: the draw in the very same place)
                if (t < 0 || own[t] >= 0) continue;
                // (a batch whatever its distance: 0.12 to 0.55 in the waterfall captures, and stray values make it anything; another draw only when near)
                if (!b->s[k].batch && !(snap_dist(&a->s[t], &b->s[k]) <= FAR)) continue;
                own[t] = (int)k; g_match[k] = t; interp_ord_paired++;
            }
        // And a batch that gained or lost a particle since A: its number of vertices changed, so
        // no draw of A has its signature, and the whole batch stood still for a picture each
        // time. It takes the nearest free draw of A (within 4 places) that is the same but for
        // that number; only the registers A's draw read as well are blended (g_part).
        g_part = (unsigned char*)realloc(g_part, b->n ? b->n : 1);
        memset(g_part, 0, b->n ? b->n : 1);
        if (b->n >= 8 && strict * 2 >= b->n && !(interp_off & 256))
            for (unsigned k = 0; k < b->n; k++) {
                if (g_match[k] >= 0) continue;
                // (The one in its place among the draws that are the same but for that number, when
                // A and B have as many of them; else only the draw at its very index. The nearest
                // free one within 4 places crossed batches over in the intro's storm, 30 effects at
                // once: streaks blended with other streaks' particles.)
                int t = -1;
                u64 sg = b->s[k].sig2;
                unsigned nb = 0, na = 0, ord = 0;
                for (unsigned j = 0; j < b->n; j++) if (b->s[j].sig2 == sg) { if (j < k) ord++; nb++; }
                for (unsigned j = 0; j < a->n; j++) if (a->s[j].sig2 == sg) { if (na == ord) t = (int)j; na++; }
                if (na != nb) t = k < a->n && a->s[k].sig2 == sg ? (int)k : -1;
                if (t < 0 || own[t] >= 0 || a->s[t].verts == b->s[k].verts) continue;
                own[t] = (int)k; g_match[k] = t; g_part[k] = 1; interp_ord_paired++;
            }
        // And a draw whose first texture changed since A (a piranha plant's head as it opens its
        // mouth to spit: no draw of A had its signature in just those frames, so the head stood
        // in B's pose while the rest of the plant moved; user 11-19): the nearest free draw of A
        // (within 4 places) that is the same but for that texture.
        if (b->n >= 8 && strict * 2 >= b->n && !(interp_off & 512))
            for (unsigned k = 0; k < b->n; k++) {
                if (g_match[k] >= 0) continue;
                int t = -1;
                for (int dlt = 0; dlt <= 4 && t < 0; dlt++)
                    for (int sgn = -1; sgn <= 1 && t < 0; sgn += 2) {
                        int j = (int)k + sgn * dlt;
                        if (j < 0 || j >= (int)a->n || own[j] >= 0 || a->s[j].sig3 != b->s[k].sig3 || a->s[j].sig == b->s[k].sig) continue;
                        t = j;
                    }
                if (t < 0) continue;
                // (a model, not a batch of particles, and near: in the intro's storm an effect's
                // batch took another effect's, the same but for its picture)
                if (b->s[k].batch || a->s[t].batch || !(snap_dist(&a->s[t], &b->s[k]) <= FAR)) continue;
                own[t] = (int)k; g_match[k] = t; interp_ord_paired++;
            }
        // And a model that shows another of its shapes in B (the plant's head with its mouth
        // open is another mesh with its own buffers, moved by the same bones: the head stood in
        // B's pose for the picture in which it opened; user 11-19): the draw of A in the very
        // same place, when it is free, was drawn with the same program into the same target,
        // has no draw of its signature in B, and is near.
        if (b->n >= 8 && strict * 2 >= b->n && !(interp_off & 1024))
            for (unsigned k = 0; k < b->n && k < a->n; k++) {
                if (g_match[k] >= 0 || own[k] >= 0) continue;
                if (a->s[k].prog != b->s[k].prog) continue;
                // (and the draws before and after it are paired in their own places: when a draw
                // came or went earlier in the frame, "the same place" is another object: the title
                // demo's ground took a wall's partner and was black for a picture)
                if ((k > 0 && g_match[k - 1] != (int)k - 1) || (k + 1 < b->n && g_match[k + 1] != (int)k + 1)) continue;
                int isnew = 1;
                for (unsigned q = 0; q < a->n && isnew; q++) isnew = a->s[q].sig != b->s[k].sig;
                if (!isnew) continue;
                int gone = 1;
                for (unsigned q = 0; q < b->n && gone; q++) gone = b->s[q].sig != a->s[k].sig;
                if (!gone || !(snap_dist(&a->s[k], &b->s[k]) <= FAR)) continue;   // (the plant's two heads: 0.003)
                own[k] = (int)k; g_match[k] = (int)k; interp_ord_paired++;
            }
    }
    // A shadow is drawn twice into the stencil: its box once counting up, and the same box again
    // counting down (every object's first pass, then all the second passes in the same order; the
    // two differ only in one colour register, which is not drawn). Wherever the two boxes are not
    // in the same place, the count is left over and the box itself shows as a dark shape. The
    // passes were paired on their own: when an object came into view between A and B, the first
    // pass of a new object took a neighbour's partner (halfway between two coins) while its second
    // pass stayed as in B, and a tall dark band stood on W1-1's wall for one picture (user 12-08,
    // burst of run604, in-between picture 2030). So the two passes are blended alike: both by the
    // nearer of their two pairings when each has one, both as in B when either has none.
    // A shadow is drawn twice into the stencil: its box once counting up, and the same box again
    // counting down (every object's first pass, then all the second passes in the same order; the
    // two differ at most in one colour register, which is not drawn). Wherever the two boxes are not
    // in the same place, the count is left over and the box itself shows as a dark shape: a tall
    // band on W1-1's wall for one picture when a new object's first pass took a neighbour's partner
    // and its second pass stayed as in B (user 12-08, run604, in-between picture 2030). And a pass
    // paired with another object of its kind stood halfway between the two (tree shadows on W1-1's
    // grass, ? block shadows in W6-4: run607): all shadows come as two long runs of draws, so when
    // an object comes or goes, a pass's own partner can lie beyond WINDOW and the nearest within it
    // is another object.
    // So shadows are paired here, by object: each object's first pass with an object of A (its kind:
    // same program and number of vertices; not the signature, as some shadows' boxes are made anew
    // each frame in another buffer), from the whole of A, when each is the other's nearest, or when
    // the nearest free one is within VOL_NEAR (shadows that alike blend to the same place whichever
    // takes which: W1-1's seven 78-vertex ones, 0.1 to 0.5% apart); the second pass with that
    // object's second pass. Otherwise both stay as in B (half a frame behind for one picture, never
    // somewhere else). Wrong objects measured 0.07 and more (run604).
    // (Tried on 12-08 and not kept: three times as near as any other object: in camera turns every
    // pass is far from its partner too, thousands left as in B (run608); leaving out the registers
    // the camera changes: an object's place is in those (c3 to c5, the model-view rows), all of a
    // kind looked alike (run612); pairs by signature and each pass apart: the 78-vertex boxes had no
    // partner at all and Mario's identical two passes broke each other, so shadows shook every other
    // picture in camera changes (user, run611; run615 and run617 showed why).)
#define VOL_KIND(x, y) ((x)->prog == (y)->prog && (x)->verts == (y)->verts)
    if (!(interp_off & 2048)) {
        static int *tb, *ta, *ba, *bb; static float *da, *db; static unsigned bcap, acap;
        if (bcap < b->n + 1) { bcap = b->n + 1; tb = (int*)realloc(tb, sizeof(int) * bcap); ba = (int*)realloc(ba, sizeof(int) * bcap); da = (float*)realloc(da, sizeof(float) * bcap); }
        if (acap < a->n + 1) { acap = a->n + 1; ta = (int*)realloc(ta, sizeof(int) * acap); bb = (int*)realloc(bb, sizeof(int) * acap); db = (float*)realloc(db, sizeof(float) * acap); }
        // each set's two passes of one object: tw[first] = second, tw[second] = -2, -1 alone or not a shadow
        for (int w = 0; w < 2; w++) {
            SnapSet* q = w ? a : b; int* tw = w ? ta : tb;
            for (unsigned k = 0; k < q->n; k++) tw[k] = -1;
            for (unsigned k = 0; k < q->n; k++) {
                if (!q->s[k].vol || tw[k] != -1) continue;
                for (unsigned k2 = k + 1; k2 < q->n; k2++)
                    if (q->s[k2].vol && tw[k2] == -1 && VOL_KIND(&q->s[k2], &q->s[k]) && vol_twins(&q->s[k], &q->s[k2])) { tw[k] = (int)k2; tw[k2] = -2; break; }
            }
        }
        unsigned pairs = 0;
        for (unsigned k = 0; k < b->n && pairs <= 60000; k++) if (b->s[k].vol && tb[k] != -2) for (unsigned t = 0; t < a->n; t++) pairs += a->s[t].vol && ta[t] != -2 && VOL_KIND(&a->s[t], &b->s[k]);
        if (pairs <= 60000) {   // (more than that: too slow to measure; the pairing above stands)
            for (unsigned k = 0; k < b->n; k++)   // the pairings above are dropped for shadows
                if (b->s[k].vol && g_match[k] >= 0) { own[g_match[k]] = -1; g_match[k] = -1; g_turn[k] = 0; if (g_part) g_part[k] = 0; }
            for (unsigned t = 0; t < a->n; t++) bb[t] = -1;
            for (unsigned k = 0; k < b->n; k++) {   // nearest both ways, first passes only
                ba[k] = -1;
                if (!b->s[k].vol || tb[k] == -2) continue;
                for (unsigned t = 0; t < a->n; t++) {
                    if (!a->s[t].vol || ta[t] == -2 || !VOL_KIND(&a->s[t], &b->s[k])) continue;
                    float d = snap_dist(&a->s[t], &b->s[k]);
                    if (ba[k] < 0 || d < da[k]) { ba[k] = (int)t; da[k] = d; }
                    if (bb[t] < 0 || d < db[t]) { bb[t] = (int)k; db[t] = d; }
                }
            }
            // mutual nearest first; then the nearest free one when near enough; then, when A and B have
            // as many objects of the kind (none came or went), the nearest free one within FAR (the last of
            // W1-1's twenty 78-vertex shadows, its nearest taken by a neighbour: run619)
            for (int round = 0; round < 3; round++)
                for (unsigned k = 0; k < b->n; k++) {
                    if (!b->s[k].vol || tb[k] == -2 || g_match[k] >= 0) continue;
                    int t = -1; float d = 0;
                    if (round == 0) { t = ba[k]; d = t >= 0 ? da[k] : 0; if (t < 0 || bb[t] != (int)k || !(d <= FAR) || own[t] >= 0) continue; }
                    else {
                        unsigned nka = 0, nkb = 0;
                        for (unsigned u = 0; u < a->n; u++) {
                            if (!a->s[u].vol || ta[u] == -2 || !VOL_KIND(&a->s[u], &b->s[k])) continue;
                            nka++;
                            if (own[u] >= 0) continue;
                            float e = snap_dist(&a->s[u], &b->s[k]);
                            if (t < 0 || e < d) { t = (int)u; d = e; }
                        }
                        if (round == 2) for (unsigned q = 0; q < b->n; q++) nkb += b->s[q].vol && tb[q] != -2 && VOL_KIND(&b->s[q], &b->s[k]);
                        if (t < 0 || !(d <= (round == 1 ? VOL_NEAR : FAR)) || (round == 2 && nka != nkb)) continue;
                    }
                    own[t] = (int)k; g_match[k] = t; dist[k] = d; interp_vol_sure++;
                    g_turn[k] = turned(&a->s[t], &b->s[k], 0);
                    if (tb[k] >= 0) {   // the second pass: that object's second pass (or the same one when A drew it once)
                        unsigned k2 = (unsigned)tb[k]; int t2 = ta[t] >= 0 && own[ta[t]] < 0 ? ta[t] : t;
                        if (t2 != t) own[t2] = (int)k2;
                        g_match[k2] = t2; dist[k2] = d; g_turn[k2] = g_turn[k]; interp_vol_sure++;
                    }
                }
            for (unsigned k = 0; k < b->n; k++) if (b->s[k].vol && g_match[k] < 0) interp_vol_loose++;
            // test: a shadow's two passes (found here on their own) blended to two places leave a band
            // of stencil: counted (receipt), 0 expected
            for (unsigned k = 0; k < b->n; k++) tb[k] = 0;
            for (unsigned k = 0; k < b->n; k++) {
                if (!b->s[k].vol || tb[k]) continue;
                for (unsigned k2 = k + 1; k2 < b->n; k2++) {
                    if (!b->s[k2].vol || tb[k2] || !VOL_KIND(&b->s[k2], &b->s[k]) || !vol_twins(&b->s[k], &b->s[k2])) continue;
                    tb[k] = tb[k2] = 1;
                    int m1 = g_match[k], m2 = g_match[k2];
                    if ((m1 < 0) != (m2 < 0) || (m1 >= 0 && m1 != m2 && !vol_twins(&a->s[m1], &a->s[m2]))) interp_vol_apart++;
                    break;
                }
            }
        }
    }
}

// A GX command of the replay, through the GPU renderer when there is one.
static void replay_op(const GxOp* o, int last) {
    const u32* d = o->d;
    switch (o->id) {
    case 0x00: interp_skipped++; break;   // upload: VRAM holds it already
    case 0x01: pica_run_list(d[0], d[1]); break;
    case 0x02:
        for (int b = 0; b < 2; b++) {
            u32 start = d[b * 3], value = d[b * 3 + 1], end = d[b * 3 + 2], width = (d[6] >> (16 * b + 8)) & 3;
            if (!start || end <= start || !vram(start, end - start)) continue;
            u32 a[4] = {start, end, value, width};
            if (pica_gx_hook && pica_gx_hook(2, a)) continue;
            if (pica_fill_hook) pica_fill_hook(start, end, value, width);
            if (width == 0) for (u32 p = start; p + 2 <= end; p += 2) wr16(p, (u16)value);
            else if (width & 2) for (u32 p = start; p + 4 <= end; p += 4) wr32(p, value);
            else for (u32 p = start; p + 3 <= end; p += 3) { wr8(p, (u8)value); wr8(p + 1, (u8)(value >> 8)); wr8(p + 2, (u8)(value >> 16)); }
        }
        break;
    case 0x03: {
        static const u32 bpp[8] = {4, 3, 2, 2, 2, 4, 4, 4};
        u32 fo = (d[4] >> 12) & 7, down = (d[4] >> 24) & 3;
        u32 ow = (d[3] & 0xFFFF) / (down ? 2 : 1), oh = (d[3] >> 16) / (down == 2 ? 2 : 1);
        if (last) {   // the in-between picture
            if (interp_out_hook) { interp_out_hook(d); break; }
            extern char msr_frames_dir[512];
            extern int msr_draw_this_frame;
            if (!msr_frames_dir[0] || !msr_draw_this_frame) break;
            void pica_write_screen_png(const char* path, u32 left_v, u32 stride, u32 format, int screen);
            u32 n = ow * oh * bpp[fo];
            u8* keep = (u8*)malloc(n);
            memcpy(keep, g_mem + d[1], n);
            if (pica_sync_hook) pica_sync_hook(d[0], (d[2] & 0xFFFF) * (d[2] >> 16) * 4);
            pica_display_transfer(d[0], d[1], d[2], d[3], d[4]);
            char path[700];
            snprintf(path, sizeof path, "%s/interp_%05u.png", msr_frames_dir, interp_frames);
            pica_write_screen_png(path, d[1], msr_fb[0].stride, msr_fb[0].format, 0);
            memcpy(g_mem + d[1], keep, n);
            free(keep);
            break;
        }
        if (!vram(d[1], ow * oh * bpp[fo])) { interp_skipped++; break; }
        if (pica_gx_hook && pica_gx_hook(3, d)) break;
        if (pica_sync_hook) pica_sync_hook(d[0], (d[2] & 0xFFFF) * (d[2] >> 16) * 4);
        pica_display_transfer(d[0], d[1], d[2], d[3], d[4]);
        if (pica_invalidate_hook) pica_invalidate_hook(d[1], ow * oh * bpp[fo]);
        break;
    }
    case 0x04: {
        u32 iw = (d[3] & 0xFFFF) * 16, ig = (d[3] >> 16) * 16, ow = (d[4] & 0xFFFF) * 16, og = (d[4] >> 16) * 16;
        u32 in_span = iw ? d[2] + d[2] / iw * ig : d[2], out_span = ow ? d[2] + d[2] / ow * og : d[2];
        if (!vram(d[1], out_span)) { interp_skipped++; break; }
        if (pica_gx_hook && pica_gx_hook(4, d)) break;
        if (pica_sync_hook) pica_sync_hook(d[0], in_span);
        pica_texture_copy(d[0], d[1], d[2], d[3], d[4], d[5]);
        if (pica_invalidate_hook) pica_invalidate_hook(d[1], out_span);
        break;
    }
    }
}

static volatile u32 g_wait_fb;         // the framebuffer whose in-between picture is waiting or being drawn
static void drop_pending(void) { if (g_pending) { g_pending = 0; g_wait_fb = 0; interp_dropped++; } }

// ---- the in-between picture on a thread of its own (Switch: core 2) --------------------------------
// Drawn on the game's core right after B's transfer, the replay kept the baton for about 5 ms of
// every frame: in heavy scenes the game's core was full (user 11-17: sound slowing down). Now the
// GX thread only hands the waiting picture to this thread, once the frame's last live command (the
// bottom screen's transfer) is done, and the game goes on to its next frame. The PICA state and
// the renderer belong to this thread until it is done: every live GX command (hle_hid_gsp.c
// gx_command), and anything else of the game's side that uses the renderer, waits in interp_join;
// the latch of a picture only notes the GPU work up to the hand-over (dk_pica.c dk_latch). The
// screen output holds B back while its in-between picture is on the way (interp_waiting_for).
int interp_async;              // Switch: 1 (main_nx.c; interp_sync.txt in the game folder keeps the old way)
void (*interp_kick_hook)(void);        // the renderer: the live work so far goes to the GPU (dk_pica.c)
void (*interp_thread_hook)(void);      // the thread's core and priority (main_nx.c)
unsigned interp_join_waits; unsigned long long interp_join_ns, interp_thread_ns;
unsigned interp_async_kicks, interp_no_bottom;
static pthread_mutex_t g_tm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tc_go = PTHREAD_COND_INITIALIZER, g_tc_done = PTHREAD_COND_INITIALIZER;
static int g_busy, g_thread_ok, g_thread_quit;
static pthread_t g_thread;
static u32 g_top_unlatched;            // the top picture transferred last, until the game shows it
static volatile int g_busy_v;          // g_busy for readers without the lock
static int g_expect_bottom, g_bottom_run;
static void run_pending(void);
void interp_join(void);
static void* replay_thread(void* arg) {
    (void)arg;
    if (interp_thread_hook) interp_thread_hook();
    pthread_mutex_lock(&g_tm);
    for (;;) {
        while (!g_busy && !g_thread_quit) pthread_cond_wait(&g_tc_go, &g_tm);
        if (g_thread_quit) break;
        pthread_mutex_unlock(&g_tm);
        unsigned long long t0 = msr_now_ns();
        run_pending();
        interp_thread_ns += msr_now_ns() - t0;
        pthread_mutex_lock(&g_tm);
        g_wait_fb = 0;
        g_busy = 0; g_busy_v = 0;
        pthread_cond_broadcast(&g_tc_done);
    }
    pthread_mutex_unlock(&g_tm);
    return 0;
}
// The quit (main_nx.c, the game threads ended): the thread ends before the renderer goes.
void interp_shutdown(void) {
    if (!g_thread_ok) return;
    interp_join();
    pthread_mutex_lock(&g_tm);
    g_thread_quit = 1;
    pthread_cond_signal(&g_tc_go);
    pthread_mutex_unlock(&g_tm);
    pthread_join(g_thread, 0);
    g_thread_ok = 0;
}
// The game shows the top picture at fb (a VBlank's latch, on a game thread between GX commands). A
// picture still waiting for the bottom screen's transfer then is too late: its frame ended without
// one (or the bottom screen is drawn first in this scene), so the next ones are handed over at once.
void interp_latched(u32 fb) {
    if (fb == g_top_unlatched) g_top_unlatched = 0;
    if (interp_async && g_pending && fb == g_pend_fb) {
        drop_pending();
        g_expect_bottom = 0; g_bottom_run = 0; interp_no_bottom++;
    }
}
// The game's side waits here before it uses the PICA state or the renderer.
void interp_join(void) {
    if (!g_busy_v) return;
    unsigned long long t0 = msr_now_ns();
    pthread_mutex_lock(&g_tm);
    while (g_busy) pthread_cond_wait(&g_tc_done, &g_tm);
    pthread_mutex_unlock(&g_tm);
    interp_join_waits++; interp_join_ns += msr_now_ns() - t0;
}
int interp_busy(void) { return g_busy_v; }
// The screen output: 1 while the in-between picture leading into the picture at fb is not made yet.
int interp_waiting_for(u32 fb) { return fb && g_wait_fb == fb; }
// Hands the waiting picture to the thread (the GX thread, between two live commands).
static void kick(void) {
    if (!g_thread_ok) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 1u << 20);
        g_thread_quit = 0;
        if (pthread_create(&g_thread, &at, replay_thread, 0)) { interp_async = 0; run_pending(); return; }
        g_thread_ok = 1;
    }
    if (interp_kick_hook) interp_kick_hook();
    interp_async_kicks++;
    g_pending = 0;
    pthread_mutex_lock(&g_tm);
    g_busy = 1; g_busy_v = 1;
    pthread_cond_signal(&g_tc_go);
    pthread_mutex_unlock(&g_tm);
}
// The waiting picture is given up (the renderer changes size between two frames).
void interp_cancel(void) { interp_join(); drop_pending(); }

// Draws the waiting in-between picture.
static void run_pending(void) {
    g_pending = 0;
    { MSR_PERF_BEGIN(PERF_MATCH); match_sets(); MSR_PERF_END(PERF_MATCH); }
#ifndef __SWITCH__
    {   // probe: MSR_INTERP_BENCH=N times the matching N times over and logs its result's checksum
        static int bench = -1; if (bench < 0) { const char* e = getenv("MSR_INTERP_BENCH"); bench = e ? atoi(e) : 0; }
        if (bench > 0) {
            unsigned long long t0 = msr_now_ns();
            for (int i = 0; i < bench; i++) match_sets();
            unsigned long long ns = (msr_now_ns() - t0) / (unsigned long long)bench;
            unsigned h = 2166136261u; unsigned bn = g_set[g_pb].n;
            for (unsigned k = 0; k < bn; k++) { h = (h ^ (unsigned)g_match[k]) * 16777619u; h = (h ^ g_turn[k]) * 16777619u; h = (h ^ (g_part ? g_part[k] : 0)) * 16777619u; }
            msr_log("interp bench: match_sets %u draws, %llu us each, result %08X", bn, ns / 1000ull, h);
        }
    }
#endif
    {   // how each in-between picture came out: a picture with under 60% of its draws paired, or with
        // nearly all of them equal to their partner (A is B: nothing to blend), shows as a stutter
        extern unsigned interp_pic_stat[4];
        unsigned bn = g_set[g_pb].n, mt = 0, same = 0;
        for (unsigned k = 0; k < bn; k++) if (g_match[k] >= 0) { mt++; if (!memcmp(g_set[g_pa].s[g_match[k]].f, g_set[g_pb].s[k].f, sizeof g_set[g_pb].s[k].f)) same++; }
        int kind = bn < 20 ? 0 : mt * 10 < bn * 6 ? 1 : same * 10 >= mt * 9 ? 2 : 0;
        interp_pic_stat[kind]++;
        static unsigned nl;
        if (kind && bn >= 100 && nl < 40) { nl++;
            // two of its unpaired draws against the draw of the same signature nearest in A
            int shown = 0;
            for (unsigned k = 0; k < bn && shown < 2; k++) {
                if (g_match[k] >= 0 || (shown == 1 && k < bn / 2)) continue;
                int bt = -1; float bd = 0;
                for (unsigned t = 0; t < g_set[g_pa].n; t++) if (g_set[g_pa].s[t].sig == g_set[g_pb].s[k].sig) { float dd = snap_dist(&g_set[g_pa].s[t], &g_set[g_pb].s[k]); if (bt < 0 || dd < bd) { bt = (int)t; bd = dd; } }
                if (bt < 0) continue;
                const Snap* x = &g_set[g_pa].s[bt]; const Snap* y = &g_set[g_pb].s[k];
                char buf[1100]; int q = 0; buf[0] = 0;
                for (int r = 0; r < 96 && q < 1000; r++) {
                    if (!((x->used[r >> 5] >> (r & 31)) & (y->used[r >> 5] >> (r & 31)) & 1) || !memcmp(&x->f[r], &y->f[r], sizeof(Vec4))) continue;
                    q += snprintf(buf + q, sizeof buf - q, " c%d%s%s(%.5g %.5g %.5g %.5g>%.5g %.5g %.5g %.5g)", r, g_global[r] ? "G" : "", ((y->own[r >> 5] >> (r & 31)) & 1) ? "o" : "", x->f[r].x, x->f[r].y, x->f[r].z, x->f[r].w, y->f[r].x, y->f[r].y, y->f[r].z, y->f[r].w);
                }
                msr_receipt("  unpaired draw %u (best in A: %d, distance %.4f, own measure %.4f):%s", k, bt, bd, snap_dist1(x, y, x->own, y->own), buf);
                shown++;
            } msr_receipt("in-between picture %s: B %u draws (A %u), %u paired, %u of them the same as their partner, %u too different, %u without a partner; windows A %u B %u",
                                                 kind == 1 ? "mostly unpaired" : "equal to its frame", bn, g_set[g_pa].n, mt, same, g_far, g_nosig, g_set_win[g_pa], g_set_win[g_pb]); }
    }
    {   // a scene change or camera cut: too little in common to blend; no in-between picture
        unsigned m = 0, n = g_set[g_pb].n;
        for (unsigned k = 0; k < n; k++) if (g_match[k] >= 0) m++;
        {   // MSR_INTERP_CUT=n (probe): every draw of the n-th in-between frame, its partner and what differs
            static int want = -2;
            if (want == -2) want = getenv("MSR_INTERP_CUT") ? atoi(getenv("MSR_INTERP_CUT")) : -3;
            static int dumped;
            if ((int)interp_frames == want || (want == -1 && n >= 140 && ((m + g_far) * 10 < n * 6 || m * 10 < n * 2) && interp_frames > (unsigned)atoi(getenv("MSR_INTERP_AFTER") ? getenv("MSR_INTERP_AFTER") : "0") && dumped++ < 2)) {
                SnapSet* A = &g_set[g_pa]; SnapSet* B = &g_set[g_pb];
                msr_log("interpcut: A %u draws, B %u draws", A->n, B->n);
                for (unsigned k = 0; k < B->n; k++) {
                    int t = g_match[k];
                    msr_log("interpcut: B%u sig %016llX used %08X%08X%08X match %d", k, (unsigned long long)B->s[k].sig, B->s[k].used[2], B->s[k].used[1], B->s[k].used[0], t);
                    // the same index in A, and what differs
                    unsigned j = k < A->n ? k : A->n - 1;
                    char buf[1500]; int q = 0;
                    for (int r = 0; r < 96 && q < 1300; r++) {
                        const float* x = &A->s[j].f[r].x; const float* y = &B->s[k].f[r].x;
                        if (!memcmp(x, y, 16)) continue;
                        q += snprintf(buf + q, sizeof buf - q, " c%d(%.4g,%.4g,%.4g,%.4g|%.4g,%.4g,%.4g,%.4g)", r, x[0], x[1], x[2], x[3], y[0], y[1], y[2], y[3]);
                    }
                    msr_log("interpcut:   vs A%u sig %016llX:%s", j, (unsigned long long)A->s[j].sig, buf);
                }
            }
        }
        // Draws whose partner is only too different (particle batches whose instances come in another
        // order each frame, World 2-2's fireflies) are drawn as in B and still count as present: the
        // frame is left out when draws with no partner at all dominate (a scene change) or under a
        // fifth blend. At a camera cut every pair is far, nothing blends, and the picture is B's.
        if ((m + g_far) * 100 < n * 35 || m * 10 < n * 2) {
            static unsigned nlog;
            if (nlog++ < 60) msr_receipt("in-between left out: %u draws (the frame before: %u), %u with a partner, %u too different, %u with no same draw in reach (%u with one further away)", n, g_set[g_pa].n, m, g_far, g_nosig, g_sigfar);
        }
        // (Was 60% present: in play, a frame where many new things come into view at once, a new
        // area's objects or a burst of effects, was left out with half its draws blending fine, and
        // the picture stood for two refreshes: a hitch every few seconds while running, 1-2. Draws
        // with no partner are only drawn as in B; 35% now.)
        if ((m + g_far) * 100 < n * 35 || m * 10 < n * 2) { interp_cuts++; interp_cut_draws += n; interp_cut_nosig += g_nosig; interp_cut_far += g_far; interp_cut_sigfar += g_sigfar; return; }
    }
    static Pica* live;
    static float (*live_lut)[256][2];
    if (!live) { live = (Pica*)malloc(sizeof(Pica)); live_lut = malloc(sizeof pica_lut); }
    memcpy(live, &g_pica, sizeof(Pica));
    memcpy(live_lut, pica_lut, sizeof pica_lut);
    memcpy(&g_pica, g_pend_pica, sizeof(Pica));
    memcpy(pica_lut, g_pend_lut, sizeof pica_lut);
    pica_lut_all_dirty();
    pica_lut_version++;
    interp_frames++;
    unsigned long long t0 = msr_now_ns();
    MSR_PERF_BEGIN(PERF_INTERP);
    interp_replay_win = g_set_win[g_pb];
    interp_replaying = 1;
    g_replay_k = 0;
    unsigned m0 = interp_matched;
    {   // MSR_INTERP_OPS=first,last (probe): the window's GX commands of those in-between frames
        static int a = -2, b;
        if (a == -2) { a = -1; const char* e = getenv("MSR_INTERP_OPS"); if (e) sscanf(e, "%d,%d", &a, &b); }
        if (a >= 0 && (int)interp_frames >= a && (int)interp_frames <= b)
            for (unsigned i = 0; i < g_pend_nops; i++)
                msr_log("interpops: frame %u op %u: %02X %08X %08X %08X %08X %08X", interp_frames, i, g_pend_ops[i].id,
                        g_pend_ops[i].d[0], g_pend_ops[i].d[1], g_pend_ops[i].d[2], g_pend_ops[i].d[3], g_pend_ops[i].d[4]);
    }
    for (unsigned i = 0; i < g_pend_nops; i++) replay_op(&g_pend_ops[i], i + 1 == g_pend_nops);
    interp_replaying = 0;
    MSR_PERF_END(PERF_INTERP);
    unsigned long long c = msr_now_ns() - t0;
    g_cost_ns = (g_cost_ns * 3 + c) / 4;
    if (c > g_cost_ns) g_cost_ns = c;   // up at once, down slowly
    msr_log("interp: frame %u: %u ops, %u draws (previous %u), replayed %u, matched %u",
            interp_frames, g_pend_nops, g_set[g_pb].n, g_set[g_pa].n, g_replay_k, interp_matched - m0);
    memcpy(&g_pica, live, sizeof(Pica));
    memcpy(pica_lut, live_lut, sizeof pica_lut);
    pica_lut_all_dirty();
    pica_lut_version++;
    pica_program_version++;   // the renderer's copy of the program is the replay's last one
    interp_draw_index = -1;
}

// The game's idle time (os/sched.c, every game thread waiting; Switch): draws the waiting picture
// when it fits before the VBlank that shows B, else drops it (B is then shown twice).
static int was_on;
void interp_replay_begin(void) { interp_enabled(); window_start(); was_on = 1; g_replay_cap = 1; }   // a capture's first frame (capture.c msr_replay)
int interp_idle(void) {
    if (!g_pending || interp_async) return 0;
    u64 msr_next_vblank_ns(void);
    if (msr_fb[0].left == g_pend_fb) { drop_pending(); return 0; }   // B is shown already
    u64 now = msr_now_ns(), vb = msr_next_vblank_ns();
    if (vb && vb > now && vb - now > g_cost_ns + 1000000ull) { run_pending(); return 1; }
    drop_pending();
    return 0;
}

// Each GX command the game submits, before it runs (live only). top_left: a display transfer into
// the top screen's left image; other_out: one into other guest memory outside VRAM (1 the right
// eye, 2 anything else: the bottom screen).
static int was_on;
void interp_gx(u32 id, const u32* d, int top_left, int other_out) {
    if (interp_enabled() <= 0) { g_last = -1; drop_pending(); was_on = 0; return; }
    if (!g_start_pica) window_start();
    if (!was_on) { was_on = 1; g_win_ok = 0; g_last = -1; }   // turned on mid-window: wait for a whole one
    if (g_pending && g_pend_after_bottom) drop_pending();   // the next frame begins: too late for it
    if (interp_async && g_pending && top_left) {   // no bottom-screen transfer came after the last frame: not waited for again
        drop_pending();
        g_expect_bottom = 0; g_bottom_run = 0; interp_no_bottom++;
    }
    if (g_nops >= MAX_OPS) g_win_ok = 0;
    else { g_ops[g_nops].id = id; memcpy(g_ops[g_nops].d, d, 28); g_nops++; }
    (void)top_left; (void)other_out;
}

// After a GX command ran (live only).
void interp_gx_done(u32 id, const u32* d, int top_left, int other_out) {
    if (top_left && interp_new_hook) interp_new_hook(d[1]);   // also while in-between pictures are off
    if (interp_on <= 0) return;
    if (other_out && !top_left) {   // a new window begins after it
        if (interp_async) {
            if (other_out == 2) {
                // expected after the top picture when it came there, before the picture was shown, 8 frames in a row
                if (!g_top_unlatched) { g_bottom_run = 0; g_expect_bottom = 0; }
                else if (g_bottom_run < 8 && ++g_bottom_run == 8) g_expect_bottom = 1;
                if (g_pending) { window_start(); kick(); return; }   // the frame's last live command is done
            }
        } else if (other_out == 2 && g_pending) g_pend_after_bottom = 1;
        window_start();
        return;
    }
    if (!top_left) return;
    {   // probe: the real picture next to the in-between one
        extern char msr_frames_dir[512];
        extern int msr_draw_this_frame;
        if (!interp_out_hook && msr_frames_dir[0] && msr_draw_this_frame && g_last >= 0 && g_win_ok) {
            void pica_write_screen_png(const char* path, u32 left_v, u32 stride, u32 format, int screen);
            char path[700];
            snprintf(path, sizeof path, "%s/real_%05u.png", msr_frames_dir, interp_frames + 1);
            pica_write_screen_png(path, d[1], msr_fb[0].stride, msr_fb[0].format, 0);
        }
    }
    int done = g_rec;
    int ok = g_win_ok && g_set[done].n > 0;
    g_top_unlatched = d[1];
    drop_pending();
    if (ok && g_last >= 0) {
        g_pa = g_last; g_pb = done;
        if (!g_pend_pica) { g_pend_pica = (Pica*)malloc(sizeof(Pica)); g_pend_lut = malloc(sizeof pica_lut); }
        memcpy(g_pend_pica, g_start_pica, sizeof(Pica));
        memcpy(g_pend_lut, g_start_lut, sizeof pica_lut);
        memcpy(g_pend_ops, g_ops, sizeof(GxOp) * g_nops);
        g_pend_nops = g_nops;
        g_pend_fb = d[1];
        g_pend_after_bottom = 0;
        g_pending = 1;
        if (interp_async) g_wait_fb = d[1];
        else if (!interp_defer) run_pending();   // at once (the idle time comes too late in SM3DL)
    }
    g_last = ok ? done : -1;
    // record the next window in the set that is neither the last one nor the waiting picture's A
    for (int k = 0; k < 3; k++) if (k != g_last && k != (g_pending ? g_pa : -1) && k != done) { g_rec = k; break; }
    window_start();
    if (interp_async && g_pending && !g_expect_bottom) kick();   // nothing more of this frame to wait for
}
