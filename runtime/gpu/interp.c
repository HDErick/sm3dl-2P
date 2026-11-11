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
// Matching: B's draws take A's in order, each the next with the same signature within a short
// window (repeated objects, coins, keep their order).
//
// Replay, right after B's top-left transfer: the PICA state goes back to the window's start, B's
// commands run again, uploads (DMA) are skipped (VRAM still holds them), fills, copies and
// transfers within VRAM run again, writes to guest memory outside VRAM are skipped, and the final
// transfer goes to the in-between picture (interp_out_hook: the Switch's GPU slot; the probe
// writes a PNG). VRAM is left as the replay made it: the next frame clears and redraws what it
// uses. Then the live PICA state comes back.
#include <math.h>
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

typedef struct { u64 sig; Vec4 f[96]; } Snap;
typedef struct { Snap* s; unsigned n; } SnapSet;
typedef struct { u32 id, d[7]; } GxOp;
typedef struct { u32 left, right, stride, format; unsigned swaps; } Fb;   // hle_hid_gsp.c MsrFramebuffer
extern Fb msr_fb[2];

volatile int interp_on = -1;   // MSR_INTERP=1 (probe); the port menu's 60 fps (Switch)
int interp_replaying;          // pica_cmd.c: draws skip the frame plan and right-eye machinery
float interp_t = 0.5f;
static SnapSet g_set[2];       // [g_cur] the window being recorded, [!g_cur] the last complete one
static int g_cur, g_prev_ok;
static GxOp g_ops[MAX_OPS];
static unsigned g_nops;
static int g_win_ok;
static Pica* g_start_pica;     // the window's PICA state at its start
static float (*g_start_lut)[256][2];
static unsigned g_replay_k;
static int* g_match;
static Vec4 g_saved_f[96];
static int g_swapped;
unsigned interp_frames, interp_draws, interp_matched, interp_skipped, interp_flat;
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

int interp_enabled(void) {
    if (interp_on < 0) interp_on = getenv("MSR_INTERP") ? 1 : 0;
    return interp_on;
}

static void window_start(void) {
    if (!g_start_pica) { g_start_pica = (Pica*)malloc(sizeof(Pica)); g_start_lut = malloc(sizeof pica_lut); }
    memcpy(g_start_pica, &g_pica, sizeof(Pica));
    memcpy(g_start_lut, pica_lut, sizeof pica_lut);
    g_set[g_cur].n = 0;
    g_nops = 0;
    g_win_ok = 1;
}

// Called by pica_cmd.c before each draw (indexed or not).
void interp_draw_pre(void) {
    if (interp_on <= 0) return;
    if (interp_replaying) {
        unsigned k = g_replay_k++;
        interp_draws++;
        if (!g_match || k >= g_set[g_cur].n || g_match[k] < 0) return;
        // without depth testing (the 2D interface: a timer digit is picked by a texture offset that
        // must jump, not slide) the draw stays as in B
        if (!(g_pica.reg[0x107] & 1)) { interp_flat++; return; }
        const Snap* a = &g_set[!g_cur].s[g_match[k]];
        float t = interp_t;
        memcpy(g_saved_f, g_pica.vs.f, sizeof g_saved_f);
        for (int i = 0; i < 96; i++) {
            const float* x = &a->f[i].x;
            float* o = &g_pica.vs.f[i].x;
            for (int c = 0; c < 4; c++) {
                float y = o[c];
                // integers kept as bit patterns (a light's kind, counts): denormal floats; B's stays
                if ((x[c] != 0 && fabsf(x[c]) < 1e-30f) || (y != 0 && fabsf(y) < 1e-30f)) continue;
                o[c] = x[c] + (y - x[c]) * t;
            }
        }
        g_swapped = 1;
        interp_matched++;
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
    SnapSet* s = &g_set[g_cur];
    if (!s->s) s->s = (Snap*)malloc(sizeof(Snap) * MAX_SNAP);
    if (s->n >= MAX_SNAP) { g_win_ok = 0; return; }
    s->s[s->n].sig = draw_sig();
    memcpy(s->s[s->n].f, g_pica.vs.f, sizeof g_pica.vs.f);
    s->n++;
}
void interp_draw_post(void) {
    if (g_swapped) { memcpy(g_pica.vs.f, g_saved_f, sizeof g_saved_f); g_swapped = 0; }
}

static void match_sets(void) {
    SnapSet* a = &g_set[!g_cur]; SnapSet* b = &g_set[g_cur];
    g_match = (int*)realloc(g_match, sizeof(int) * (b->n ? b->n : 1));
    unsigned j = 0;
    for (unsigned k = 0; k < b->n; k++) {
        g_match[k] = -1;
        for (unsigned t = j; t < a->n && t < j + WINDOW; t++)
            if (a->s[t].sig == b->s[k].sig) { g_match[k] = (int)t; j = t + 1; break; }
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

// Each GX command the game submits, before it runs (live only). is_top_left: a display transfer
// into the top screen's left image; other_out: a display transfer into other guest memory outside
// VRAM (the bottom screen, the right eye).
void interp_gx(u32 id, const u32* d, int is_top_left, int other_out) {
    static int was_on;
    if (interp_enabled() <= 0) { g_prev_ok = 0; was_on = 0; return; }
    if (!g_start_pica) window_start();
    if (!was_on) { was_on = 1; g_win_ok = 0; g_prev_ok = 0; }   // turned on mid-window: wait for a whole one
    if (g_nops >= MAX_OPS) g_win_ok = 0;
    else { g_ops[g_nops].id = id; memcpy(g_ops[g_nops].d, d, 28); g_nops++; }
    (void)is_top_left; (void)other_out;
}

// After a GX command ran (live only).
void interp_gx_done(u32 id, const u32* d, int is_top_left, int other_out) {
    if (interp_on <= 0) return;
    if (other_out && !is_top_left) { window_start(); return; }   // a new window begins after it
    if (!is_top_left) return;
    {   // probe: the real picture next to the in-between one
        extern char msr_frames_dir[512];
        extern int msr_draw_this_frame;
        if (!interp_out_hook && msr_frames_dir[0] && msr_draw_this_frame && g_prev_ok && g_win_ok) {
            void pica_write_screen_png(const char* path, u32 left_v, u32 stride, u32 format, int screen);
            char path[700];
            snprintf(path, sizeof path, "%s/real_%05u.png", msr_frames_dir, interp_frames + 1);
            pica_write_screen_png(path, d[1], msr_fb[0].stride, msr_fb[0].format, 0);
        }
    }
    if (g_prev_ok && g_win_ok && g_set[g_cur].n) {
        match_sets();
        static Pica* live;
        static float (*live_lut)[256][2];
        if (!live) { live = (Pica*)malloc(sizeof(Pica)); live_lut = malloc(sizeof pica_lut); }
        memcpy(live, &g_pica, sizeof(Pica));
        memcpy(live_lut, pica_lut, sizeof pica_lut);
        memcpy(&g_pica, g_start_pica, sizeof(Pica));
        memcpy(pica_lut, g_start_lut, sizeof pica_lut);
        pica_lut_version++;
        interp_frames++;
        interp_replaying = 1;
        g_replay_k = 0;
        unsigned m0 = interp_matched;
        for (unsigned i = 0; i < g_nops; i++) replay_op(&g_ops[i], i + 1 == g_nops);
        interp_replaying = 0;
        msr_log("interp: frame %u: %u ops, %u draws (previous %u), replayed %u, matched %u",
                interp_frames, g_nops, g_set[g_cur].n, g_set[!g_cur].n, g_replay_k, interp_matched - m0);
        memcpy(&g_pica, live, sizeof(Pica));
        memcpy(pica_lut, live_lut, sizeof pica_lut);
        pica_lut_version++;
    }
    g_prev_ok = g_win_ok && g_set[g_cur].n > 0;
    g_cur = !g_cur;
    window_start();
}
