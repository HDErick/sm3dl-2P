// SM3DL-nx (from MSR-nx): the port menu. Hold minus (half a second) to open it; a short tap of minus still reaches
// the game as Select. Up/down picks a row, left/right changes it, A confirms, B or minus closes.
// Button mapping: pick a 3DS button, press A, then the Switch button for it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <switch.h>
#include "port_menu.h"
#include "msr_log.h"
#include "msr_cpu.h"

void dkr_set_sync_mode(int m);   // gpu/dk/dk_pica.c
void dkr_set_img_path(int on);    // gpu/dk/dk_pica.c
void dkr_set_scale(int halves);   // gpu/dk/dk_pica.c
// settings.ini keeps the index it always had (0-3); 2.5x came later and is index 4
static const int k_scale_halves[5] = {2, 3, 4, 6, 5};   // 1x, 1.5x, 2x, 3x, 2.5x
static const char* const k_scale_name[5] = {"1x", "1.5x", "2x", "3x", "2.5x"};
static const int k_scale_order[5] = {0, 1, 2, 4, 3};    // menu order, smallest first
extern volatile u32 msr_frame_limit_ms;   // os/sched.c
extern volatile int msr_fps60;
extern volatile int interp_on;   // gpu/interp.c: in-between frames (60 pictures a second)
static void fps_apply(void) { msr_fps60 = g_set.fps60; interp_on = g_set.fps60 ? 1 : 0; }

PortSettings g_set;
int g_menu_open;
int g_map_view;
int g_auto_bottom;
static int g_beam_request;
int port_menu_beam_request(void) { int r = g_beam_request; g_beam_request = 0; return r; }
static char g_path[256];
// Save backups (main_nx.c copies the save into save_backups/ at every start): the port menu lists
// them, newest first; A twice puts the chosen one back. That happens once the game has stopped:
// SM3DL-nx closes (main_nx.c, quit), so the game cannot write over it, and loads it at the next start.
#define BK_DIR "sdmc:/switch/sm3dl/save_backups"
static char g_bk[8][48];
static int g_bk_n, g_bk_i, g_bk_armed;
static void backups_scan(void) {
    g_bk_n = 0; g_bk_i = 0; g_bk_armed = 0;
    DIR* d = opendir(BK_DIR);
    if (!d) return;
    char all[64][48]; int n = 0; struct dirent* e;
    while ((e = readdir(d)) && n < 64) if (!strncmp(e->d_name, "GameData-", 9) && strlen(e->d_name) < 48) snprintf(all[n++], 48, "%s", e->d_name);
    closedir(d);
    for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (strcmp(all[a], all[b]) < 0) { char t[48]; memcpy(t, all[a], 48); memcpy(all[a], all[b], 48); memcpy(all[b], t, 48); }
    for (int a = 0; a < n && a < 8; a++) memcpy(g_bk[g_bk_n++], all[a], 48);
}
char port_menu_restore_path[300];   // main_nx.c: copied over the save at quit
volatile int port_menu_quit_request;

static int g_row, g_wait_bind = -1, g_dirty = 1;
static u32 g_panel[PANEL_W * PANEL_H];

extern volatile int sched_pause_request;   // os/sched.c holds the game at its next switch while set

static const char* k_layout_names[LAYOUT_COUNT] = {"Top large, bottom small", "Side by side", "Stacked", "Single screen"};
static const char* k_clock_names[CLOCK_COUNT] = {"Stock (1020 MHz)", "Boost (1785 MHz)"};
static const char* k_bind_names[NBIND] = {"3DS A", "3DS B", "3DS X", "3DS Y", "3DS L", "3DS R", "3DS Start", "3DS Select", "Item box"};
static const int k_bind_bits[NBIND] = {B3_A, B3_B, B3_X, B3_Y, B3_L, B3_R, B3_START, B3_SELECT, -1};   // -1: not a 3DS button
static const u64 k_bind_default[NBIND] = {HidNpadButton_A, HidNpadButton_B, HidNpadButton_X, HidNpadButton_Y,
                                          HidNpadButton_L, HidNpadButton_R, HidNpadButton_Plus, HidNpadButton_Minus,
                                          HidNpadButton_ZR};
static const struct { u64 b; const char* name; } k_sw[] = {
    {HidNpadButton_A, "A"}, {HidNpadButton_B, "B"}, {HidNpadButton_X, "X"}, {HidNpadButton_Y, "Y"},
    {HidNpadButton_L, "L"}, {HidNpadButton_R, "R"}, {HidNpadButton_ZL, "ZL"}, {HidNpadButton_ZR, "ZR"},
    {HidNpadButton_Plus, "Plus"}, {HidNpadButton_Minus, "Minus (tap)"}, {HidNpadButton_StickL, "Left stick click"},
    {HidNpadButton_StickR, "Right stick click"},
};
#define NSW (sizeof k_sw / sizeof k_sw[0])

static const char* sw_name(u64 b) {
    for (unsigned k = 0; k < NSW; k++) if (k_sw[k].b == b) return k_sw[k].name;
    return "(none)";
}

enum { ROW_LAYOUT, ROW_WIDE, ROW_SCALE, ROW_DRS, ROW_AA, ROW_HD, ROW_MOTION, ROW_MOTION_SENS, ROW_RUMBLE, ROW_CAM, ROW_CAM_INV, ROW_SCHEME, ROW_SMOOTH, ROW_HUD, ROW_RATE, ROW_CLOCK, ROW_GPU, ROW_FPS, ROW_SYNC, ROW_COPIES, ROW_CH_LIVES, ROW_CH_COINS, ROW_CH_JUMP, ROW_CH_ITEM, ROW_RESTORE, ROW_BIND0, ROW_RESET = ROW_BIND0 + NBIND, ROW_CLOSE, ROW_CONTROLS, ROW_BACK, NROWS };
// Two pages: the main one, and Controls (motion, rumble, the button mapping). Each lists its rows in
// order; a negative entry is a gap before the next row.
#define GAP (-1)
static const int k_page_main[] = {ROW_LAYOUT, ROW_WIDE, ROW_HUD, ROW_SCALE, ROW_DRS, ROW_AA, ROW_SMOOTH, ROW_HD, ROW_RATE, ROW_CLOCK, ROW_GPU, ROW_FPS, ROW_SYNC, ROW_COPIES,
                                  GAP, ROW_CH_LIVES, ROW_CH_COINS, ROW_CH_JUMP, ROW_CH_ITEM, GAP, ROW_RESTORE, ROW_CONTROLS, ROW_CLOSE};
static const int k_page_ctrl[] = {ROW_SCHEME, ROW_CAM, ROW_CAM_INV, ROW_MOTION, ROW_MOTION_SENS, ROW_RUMBLE, GAP, ROW_BIND0, ROW_BIND0 + 1, ROW_BIND0 + 2, ROW_BIND0 + 3, ROW_BIND0 + 4, ROW_BIND0 + 5,
                                  ROW_BIND0 + 6, ROW_BIND0 + 7, ROW_BIND0 + 8, GAP, ROW_RESET, ROW_BACK};
static int g_page;   // 0 main, 1 controls
static const int* page_rows(int* n) {
    if (g_page) { *n = (int)(sizeof k_page_ctrl / sizeof k_page_ctrl[0]); return k_page_ctrl; }
    *n = (int)(sizeof k_page_main / sizeof k_page_main[0]);
    return k_page_main;
}
// the row id at the selection (g_row counts the page's rows, gaps not)
static int page_row(int sel) {
    int n; const int* rows = page_rows(&n);
    for (int i = 0, k = 0; i < n; i++) { if (rows[i] == GAP) continue; if (k++ == sel) return rows[i]; }
    return ROW_CLOSE;
}
static int page_count(void) { int n, c = 0; const int* rows = page_rows(&n); for (int i = 0; i < n; i++) if (rows[i] != GAP) c++; return c; }

// ---- clocks -----------------------------------------------------------------------------------------
// The clocks the system had when the port first changed one, put back when the port exits.
// GPU choices (sys-clk's list): 0 the system's own (307 handheld, 768 docked), then 460 (the most
// handheld games get), 614 and 768 (docked speed).
static const u32 k_gpu_hz[GPU_COUNT] = {0, 460800000u, 614400000u, 768000000u};
static const char* k_gpu_names[GPU_COUNT] = {"System default", "460 MHz", "614 MHz", "768 MHz (docked)"};
static int g_clk_ok = -1;
static ClkrstSession g_cpu, g_gpu;
static u32 g_cpu_orig, g_gpu_orig;
static int clk_open(void) {
    if (g_clk_ok < 0) {
        g_clk_ok = hosversionAtLeast(8, 0, 0) && R_SUCCEEDED(clkrstInitialize()) &&
                   R_SUCCEEDED(clkrstOpenSession(&g_cpu, PcvModuleId_CpuBus, 3)) &&
                   R_SUCCEEDED(clkrstOpenSession(&g_gpu, PcvModuleId_GPU, 3));
        if (g_clk_ok) { clkrstGetClockRate(&g_cpu, &g_cpu_orig); clkrstGetClockRate(&g_gpu, &g_gpu_orig); }
    }
    return g_clk_ok;
}
static void clock_apply(void) {
    if (!clk_open()) return;
    u32 hz = g_set.clock == CLOCK_BOOST ? 1785000000u : 1020000000u;
    clkrstSetClockRate(&g_cpu, hz);
    u32 now = 0;
    clkrstGetClockRate(&g_cpu, &now);
    msr_receipt("menu: CPU clock set to %u MHz (reads back %u MHz)", hz / 1000000, now / 1000000);
}
static void gpu_apply(void) {
    if (!clk_open()) return;
    u32 hz = k_gpu_hz[g_set.gpu] ? k_gpu_hz[g_set.gpu] : g_gpu_orig;
    if (hz) clkrstSetClockRate(&g_gpu, hz);
    u32 now = 0;
    clkrstGetClockRate(&g_gpu, &now);
    msr_receipt("menu: GPU clock set to %s (reads back %u MHz)", k_gpu_names[g_set.gpu], now / 1000000);
}
// The port's clocks again after the system changed them (docking switches the GPU clock), and the
// system's own back when the port exits.
void port_menu_clocks_refresh(void) {
    if (g_clk_ok != 1) return;
    u32 now = 0;
    if (g_set.gpu) { clkrstGetClockRate(&g_gpu, &now); if (now != k_gpu_hz[g_set.gpu]) clkrstSetClockRate(&g_gpu, k_gpu_hz[g_set.gpu]); }
    if (g_set.clock == CLOCK_BOOST) { clkrstGetClockRate(&g_cpu, &now); if (now != 1785000000u) clkrstSetClockRate(&g_cpu, 1785000000u); }
}
void port_menu_clocks_restore(void) {
    if (g_clk_ok != 1) return;
    if (g_cpu_orig) clkrstSetClockRate(&g_cpu, g_cpu_orig);
    if (g_gpu_orig) clkrstSetClockRate(&g_gpu, g_gpu_orig);
}

int port_menu_scale_halves(void) { return k_scale_halves[g_set.scale]; }

// ---- cheats -----------------------------------------------------------------------------------
// The current player's record (0x60 bytes, also what the save holds), as the game finds it
// (F_002913C4 then F_0025BB48): [0x3E23C4] +0x14 +0x1C +0x90 +0x1B0 +0x20 = the game data, whose
// +4 is the records and +8 the current index. In it: +0x04 coins (u8, the coin code at 0x138BA0
// wraps 99 -> 0 with a 1-up), +0x06 power-up, +0x07 the item box (u8; 1 Mushroom, 2 Fire Flower,
// 3 Super Leaf, 4 Statue Leaf, 5 Boomerang Flower, 6 P-Wing, the numbering of the community
// Action Replay codes; written by 0x251988), +0x3E lives (s16, at most 1110: 0x138C38/0x138C7C).
// The same object's +0x24 is the course's live copy, which the item box polls (+8; the community
// Action Replay "Lower Slot" code writes this byte). Every pointer is checked to lie in the
// game's heap before it is followed.
static const char* const k_item_names[7] = {"Off", "Mushroom", "Fire Flower", "Super Leaf", "Statue Leaf", "Boomerang", "P-Wing"};
// Moon jump speeds (float bits, upward per frame while B is held): Gentle 3.0, Strong 32.0 (the AR code's)
static const char* const k_jump_names[3] = {"Off", "Gentle", "Strong"};
static void cheats_flags(void) {
    static const u32 speed[3] = {0, 0x40400000u, 0x42000000u};
    extern volatile u32 msr_cheat_moonjump;
    msr_cheat_moonjump = speed[g_set.cheat_jump];
}
static int heap_ptr(u32 a) { return a >= 0x14000000u && a < 0x18000000u - 0x200u; }
void port_menu_cheats_apply(void) {
    { extern volatile int msr_cheat_item; msr_cheat_item = g_set.cheat_item; }   // the course's live box: os/hle_hid_gsp.c msr_course_frame
    if (!g_set.cheat_lives && !g_set.cheat_coins && !g_set.cheat_item) return;
    u32 p = rd32(0x3E23C4u);
    static const u16 path[4] = {0x14, 0x1C, 0x90, 0x1B0};
    for (int k = 0; k < 4; k++) {
        if (!heap_ptr(p)) return;
        p = rd32(p + path[k]);
    }
    if (!heap_ptr(p)) return;
    u32 live = rd32(p + 0x24);   // the course's live copy (F_0025BB58): +0 coins, +4 power-up, +8 item box, +0x18 timer
    p = rd32(p + 0x20);
    if (!heap_ptr(p)) return;
    u32 base = rd32(p + 4), idx = rd32(p + 8);
    if (!heap_ptr(base) || idx > 7) return;
    u32 rec = base + idx * 0x60u;
    if (g_set.cheat_lives && (s16)rd16(rec + 0x3E) < 99) wr16(rec + 0x3E, 99);
    if (g_set.cheat_coins && rd8(rec + 4) != 99) wr8(rec + 4, 99);
    {   // item box values (test log, on change): live +0x20, live +8, record +7, record +8
        static u32 last = ~0u;
        u32 v = (heap_ptr(live) ? (rd8(live + 0x20) << 24) | (rd8(live + 8) << 16) : 0xFFFF0000u) | (rd8(rec + 7) << 8) | rd8(rec + 8);
        if (v != last) { last = v; msr_receipt("cheat: item box live+20 %02X live+8 %02X rec+7 %02X rec+8 %02X", v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF); }
    }
    if (g_set.cheat_item) {   // the record (what a new scene starts from)
        if (rd8(rec + 7) != (u8)g_set.cheat_item) wr8(rec + 7, (u8)g_set.cheat_item);
    }
}

// ---- settings file ----------------------------------------------------------------------------------
static void save(void) {
    // written in place: the SD card cannot rename over an existing file (learned on MPH-nx)
    FILE* f = fopen(g_path, "w");
    if (!f) return;
    fprintf(f, "layout=%d\nclock=%d\ngpu=%d\nfps=%d\nsync=%d\ncopies=%d\nscale=%d\nfps60=%d\ndrs=%d\nhd=%d\nmotion=%d\nwide=%d\naa=%d\nrumble=%d\ncam=%d\ncam_inv=%d\nhud=%d\nmotion_sens=%d\nscheme=%d\nsmooth_tex=%d\ncheat_lives=%d\ncheat_coins=%d\ncheat_jump=%d\ncheat_item=%d\n", g_set.layout, g_set.clock, g_set.gpu, g_set.show_fps, g_set.sync, g_set.copies, g_set.scale, g_set.fps60, g_set.drs, g_set.hd, g_set.motion, g_set.wide, g_set.aa, g_set.rumble, g_set.cam, g_set.cam_inv, g_set.hud, g_set.motion_sens, g_set.scheme, g_set.smooth_tex, g_set.cheat_lives, g_set.cheat_coins, g_set.cheat_jump, g_set.cheat_item);
    for (int k = 0; k < NBIND; k++) fprintf(f, "bind%d=%llu\n", k, (unsigned long long)g_set.bind[k]);
    fclose(f);
}

void port_menu_init(const char* settings_path) {
    snprintf(g_path, sizeof g_path, "%s", settings_path);
    g_set.layout = LAYOUT_BIG_SMALL;
    g_set.clock = CLOCK_STOCK;
    g_set.drs = 1;    // automatic resolution on unless the file says otherwise
    g_set.scale = 4;  // 2.5x: 3x was too heavy in busy places and when loading (user playtests)
    g_set.hd = 1;     // HD textures on when there is a pack
    g_set.motion = 1; // motion controls on
    g_set.wide = 1;   // widescreen on (single-screen layout)
    g_set.aa = 1;     // smooth edges on
    g_set.rumble = 1; // rumble on
    g_set.cam = 1;    // right stick camera
    g_set.hud = 1;    // single screen: the corner HUD
    g_set.smooth_tex = 1;   // smooth textures on
    g_set.scheme = 1; // Nintendo Switch control scheme (user 11-15: the default)
    g_set.sync = 1;   // Fewer waits: played on since MSR-nx test 13 without problems; also clean on SM3DL with the frame plan off
    memcpy(g_set.bind, k_bind_default, sizeof g_set.bind);
    FILE* f = fopen(g_path, "r");
    int found = 0;
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            int v, k;
            unsigned long long b;
            if (sscanf(line, "layout=%d", &v) == 1 && v >= 0 && v < LAYOUT_COUNT) g_set.layout = v;
            else if (sscanf(line, "clock=%d", &v) == 1 && v >= 0 && v < CLOCK_COUNT) g_set.clock = v;
            else if (sscanf(line, "fps=%d", &v) == 1) g_set.show_fps = v != 0;
            else if (sscanf(line, "gpu=%d", &v) == 1 && v >= 0 && v < GPU_COUNT) g_set.gpu = v;
            else if (sscanf(line, "sync=%d", &v) == 1 && v >= 0 && v < 3) g_set.sync = v;
            else if (sscanf(line, "copies=%d", &v) == 1) g_set.copies = v != 0;
            else if (sscanf(line, "scale=%d", &v) == 1 && v >= 0 && v < 5) g_set.scale = v;
            else if (sscanf(line, "fps60=%d", &v) == 1) g_set.fps60 = v != 0;
            else if (sscanf(line, "drs=%d", &v) == 1) g_set.drs = v != 0;
            else if (sscanf(line, "hd=%d", &v) == 1) g_set.hd = v != 0;
            else if (sscanf(line, "motion=%d", &v) == 1 && v >= 0 && v < 3) g_set.motion = v;
            else if (sscanf(line, "wide=%d", &v) == 1) g_set.wide = v != 0;
            else if (sscanf(line, "aa=%d", &v) == 1) g_set.aa = v != 0;
            else if (sscanf(line, "rumble=%d", &v) == 1) g_set.rumble = v != 0;
            else if (sscanf(line, "cam=%d", &v) == 1 && v >= 0 && v < 3) g_set.cam = v;
            else if (sscanf(line, "cam_inv=%d", &v) == 1) g_set.cam_inv = v != 0;
            else if (sscanf(line, "hud=%d", &v) == 1) g_set.hud = v != 0;
            else if (sscanf(line, "motion_sens=%d", &v) == 1 && v >= 0 && v < 3) g_set.motion_sens = v;
            else if (sscanf(line, "scheme=%d", &v) == 1 && v >= 0 && v < 2) g_set.scheme = v;
            else if (sscanf(line, "smooth_tex=%d", &v) == 1) g_set.smooth_tex = v != 0;
            else if (sscanf(line, "cheat_lives=%d", &v) == 1) g_set.cheat_lives = v != 0;
            else if (sscanf(line, "cheat_coins=%d", &v) == 1) g_set.cheat_coins = v != 0;
            else if (sscanf(line, "cheat_jump=%d", &v) == 1 && v >= 0 && v < 3) g_set.cheat_jump = v;
            else if (sscanf(line, "cheat_item=%d", &v) == 1 && v >= 0 && v < 7) g_set.cheat_item = v;
            else if (sscanf(line, "bind%d=%llu", &k, &b) == 2 && k >= 0 && k < NBIND) g_set.bind[k] = b;
        }
        fclose(f);
        found = 1;
    }
    dkr_set_sync_mode(g_set.sync);
    dkr_set_img_path(!g_set.copies);
    dkr_set_scale(k_scale_halves[g_set.scale]);
    fps_apply();
    cheats_flags();
    { extern volatile int dkr_hd_on; dkr_hd_on = g_set.hd; }
    msr_receipt("menu: settings %s: layout %s, CPU clock %s", found ? "loaded" : "default", k_layout_names[g_set.layout],
                k_clock_names[g_set.clock]);
    if (g_set.clock != CLOCK_STOCK) clock_apply();
    if (g_set.gpu) gpu_apply();
}

// ---- drawing ----------------------------------------------------------------------------------------
static void fill(int x, int y, int w, int h, u32 c) {
    for (int j = y; j < y + h; j++)
        if (j >= 0 && j < PANEL_H)
            for (int i = x; i < x + w; i++)
                if (i >= 0 && i < PANEL_W) g_panel[j * PANEL_W + i] = c;
}

// libnx's console font: 256 glyphs of 16x16, one little-endian u16 per row, bit 15 the left pixel
// (test 11 read bit 0 as the left one and drew every letter mirrored).
static void text_to(u32* buf, int bw, int bh, int x, int y, const char* s, u32 c) {
    const u16* font = (const u16*)consoleGetDefault()->font.gfx;
    for (; *s; s++, x += 16) {
        const u16* g = font + 16 * (u8)*s;
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 16; b++)
                if ((g[r] >> (15 - b)) & 1) {
                    int px = x + b, py = y + r;
                    if (px >= 0 && px < bw && py >= 0 && py < bh) buf[py * bw + px] = c;
                }
    }
}
static void text(int x, int y, const char* s, u32 c) { text_to(g_panel, PANEL_W, PANEL_H, x, y, s, c); }

#define RGBA(r, g, b) (0xFF000000u | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
static void draw(void) {
    fill(0, 0, PANEL_W, PANEL_H, RGBA(16, 20, 32));
    fill(0, 0, PANEL_W, 4, RGBA(230, 120, 30));
    fill(0, PANEL_H - 4, PANEL_W, 4, RGBA(230, 120, 30));
    text(24, 16, g_page ? "SM3DL-nx port menu: Controls" : "SM3DL-nx port menu", RGBA(255, 200, 120));
    int y = 56, npr;
    const int* prow = page_rows(&npr);
    for (int pi = 0, si = 0; pi < npr; pi++) {
        if (prow[pi] == GAP) { y += 10; continue; }
        int r = prow[pi];
        int sel = si++ == g_row;
        if (sel) fill(12, y - 2, PANEL_W - 24, 19, RGBA(50, 70, 110));
        u32 c = sel ? RGBA(255, 255, 255) : RGBA(190, 200, 215);
        char v[64] = "";
        const char* label = "";
        if (r == ROW_LAYOUT) { label = "Screen layout"; snprintf(v, sizeof v, "< %s >", k_layout_names[g_set.layout]); }
        else if (r == ROW_CLOCK) { label = "CPU clock"; snprintf(v, sizeof v, "< %s >", k_clock_names[g_set.clock]); }
        else if (r == ROW_GPU) { label = "GPU clock"; snprintf(v, sizeof v, "< %s >", k_gpu_names[g_set.gpu]); }
        else if (r == ROW_SYNC) { static const char* sn[3] = {"Safe", "Fewer waits", "Lean"}; label = "GPU sync"; snprintf(v, sizeof v, "< %s >", sn[g_set.sync]); }
        else if (r == ROW_SCALE) { label = "3D screen resolution"; snprintf(v, sizeof v, "< %s%s >", k_scale_name[g_set.scale], g_set.scale == 0 ? " (native)" : ""); }
        else if (r == ROW_DRS) { label = "  Lower it when the GPU is busy"; snprintf(v, sizeof v, "< %s >", g_set.drs ? "On" : "Off"); }
        else if (r == ROW_HD) { extern int texpack_loaded(void); label = "HD textures"; snprintf(v, sizeof v, "< %s >", !texpack_loaded() ? "no pack" : g_set.hd ? "On" : "Off"); }
        else if (r == ROW_WIDE) { label = "  Widescreen (single screen)"; snprintf(v, sizeof v, "< %s >", g_set.wide ? "On (16:9)" : "Off (5:3)"); }
        else if (r == ROW_SMOOTH) { label = "Smooth textures (no shimmer)"; snprintf(v, sizeof v, "< %s >", g_set.smooth_tex ? "On" : "Off"); }
        else if (r == ROW_AA) { label = "Smooth edges (FXAA)"; snprintf(v, sizeof v, "< %s >", g_set.aa ? "On" : "Off"); }
        else if (r == ROW_MOTION) { static const char* mn[3] = {"Off", "On", "On, inverted"}; label = "Motion controls (tilt)"; snprintf(v, sizeof v, "< %s >", mn[g_set.motion]); }
        else if (r == ROW_CAM) { static const char* cn[3] = {"Off", "On", "On"}; label = "Camera on the right stick"; snprintf(v, sizeof v, "< %s >", cn[g_set.cam]); }
        else if (r == ROW_HUD) { label = "  Corner HUD (single screen)"; snprintf(v, sizeof v, "< %s >", g_set.hud ? "On" : "Off"); }
        else if (r == ROW_CAM_INV) { label = "  Camera direction"; snprintf(v, sizeof v, "< %s >", g_set.cam_inv ? "Reversed" : "Normal"); }
        else if (r == ROW_MOTION_SENS) { static const char* sn[3] = {"Low", "Medium", "High"}; label = "  Motion sensitivity"; snprintf(v, sizeof v, "< %s >", sn[g_set.motion_sens % 3]); }
        else if (r == ROW_SCHEME) { label = "Control scheme"; snprintf(v, sizeof v, "< %s >", g_set.scheme ? "Nintendo Switch" : "3DS original"); }
        else if (r == ROW_RUMBLE) { label = "Rumble"; snprintf(v, sizeof v, "< %s >", g_set.rumble ? "On" : "Off"); }
        else if (r == ROW_CH_LIVES) { label = "Cheat: infinite lives"; snprintf(v, sizeof v, "< %s >", g_set.cheat_lives ? "On" : "Off"); }
        else if (r == ROW_CH_COINS) { label = "Cheat: infinite coins"; snprintf(v, sizeof v, "< %s >", g_set.cheat_coins ? "On" : "Off"); }
        else if (r == ROW_CH_JUMP) { label = "Cheat: moon jump (hold B)"; snprintf(v, sizeof v, "< %s >", k_jump_names[g_set.cheat_jump]); }
        else if (r == ROW_CH_ITEM) { label = "Cheat: item box"; snprintf(v, sizeof v, "< %s >", k_item_names[g_set.cheat_item]); }
        else if (r == ROW_COPIES) { label = "Copies"; snprintf(v, sizeof v, "< %s >", g_set.copies ? "Through VRAM" : "From images"); }
        else if (r == ROW_RATE) { label = "Frame rate"; snprintf(v, sizeof v, "< %s >", g_set.fps60 ? "60 (in-between frames)" : "30 (the game's own)"); }
        else if (r == ROW_FPS) { label = "Frame counter"; snprintf(v, sizeof v, "< %s >", g_set.show_fps ? "On" : "Off"); }
        else if (r == ROW_RESTORE) {
            label = "Restore save backup";
            if (!g_bk_n) snprintf(v, sizeof v, "none yet");
            else if (g_bk_armed) snprintf(v, sizeof v, "A again: restore and close");
            else { const char* q = g_bk[g_bk_i] + 9;   // YYYYMMDD-HHMMSS
                   snprintf(v, sizeof v, "< %.4s-%.2s-%.2s %.2s:%.2s >", q, q + 4, q + 6, q + 9, q + 11); }
        }
        else if (r < ROW_RESET) {
            int k = r - ROW_BIND0;
            label = k_bind_names[k];
            // the Switch scheme's buttons are fixed (port_menu_buttons): shown, not changed here
            static const char* k_sw_scheme[NBIND] = {"A", "B", "X", "Y", "L or ZL", "R or ZR", "Plus", "-", "Minus (tap)"};
            if (g_set.scheme) snprintf(v, sizeof v, "%s", k_sw_scheme[k]);
            else if (g_wait_bind == k) snprintf(v, sizeof v, "press a Switch button...");
            else snprintf(v, sizeof v, "%s", sw_name(g_set.bind[k]));
        } else if (r == ROW_RESET) label = "Reset button mapping";
        else if (r == ROW_CONTROLS) { label = "Controls..."; snprintf(v, sizeof v, "camera, motion, rumble, buttons"); }
        else if (r == ROW_BACK) label = "Back";
        else label = "Back to the game";
        text(24, y, label, c);
        text(PANEL_W - 24 - 16 * (int)strlen(v), y, v, sel ? RGBA(255, 210, 120) : c);
        y += 22;
    }
    text(24, PANEL_H - 30, "Up/Down choose  Left/Right change  A set  B back", RGBA(140, 150, 170));
}

const u32* port_menu_panel(void) {
    if (!g_dirty) return 0;
    g_dirty = 0;
    draw();
    return g_panel;
}

// ---- input --------------------------------------------------------------------------------------------
static void open_menu(int open) {
    g_menu_open = open;
    sched_pause_request = open;
    if (open) { g_page = 0; if (g_row >= page_count()) g_row = 0; backups_scan(); }
    g_wait_bind = -1;
    g_dirty = 1;
    msr_receipt("menu: %s", open ? "opened (game paused)" : "closed");
    if (!open) save();
}

u32 port_menu_input(u64 held) {
    static u64 prev;
    static unsigned long long minus_since, select_until;
    static int minus_used;
    u64 down = held & ~prev;
    prev = held;
    unsigned long long now = armTicksToNs(armGetSystemTick());

    if (g_menu_open) {
        if (g_wait_bind >= 0) {
            for (unsigned k = 0; k < NSW; k++)
                if (down & k_sw[k].b) {
                    g_set.bind[g_wait_bind] = k_sw[k].b;
                    g_wait_bind = -1;
                    g_dirty = 1;
                    break;
                }
            return 0;
        }
        int dx = !!(down & (HidNpadButton_Right | HidNpadButton_StickLRight)) - !!(down & (HidNpadButton_Left | HidNpadButton_StickLLeft));
        int nr = page_count();
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) { g_row = (g_row + 1) % nr; g_dirty = 1; }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) { g_row = (g_row + nr - 1) % nr; g_dirty = 1; }
        int cur = page_row(g_row);
        if (dx && cur == ROW_LAYOUT) { g_set.layout = (g_set.layout + LAYOUT_COUNT + dx) % LAYOUT_COUNT; g_dirty = 1; }
        if (dx && cur == ROW_GPU) { g_set.gpu = (g_set.gpu + GPU_COUNT + dx) % GPU_COUNT; gpu_apply(); g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_COPIES) {
            g_set.copies = !g_set.copies;
            dkr_set_img_path(!g_set.copies);
            msr_receipt("menu: copies %s", g_set.copies ? "through VRAM" : "from images");
            g_dirty = 1;
        }
        if (dx && cur == ROW_SCALE) {
            { int pos = 0; while (k_scale_order[pos] != g_set.scale) pos++;
              g_set.scale = k_scale_order[(pos + 5 + dx) % 5]; }
            dkr_set_scale(k_scale_halves[g_set.scale]);
            msr_receipt("menu: 3D screen resolution %s", k_scale_name[g_set.scale]);
            g_dirty = 1;
        }
        if (dx && cur == ROW_SYNC) { g_set.sync = (g_set.sync + 3 + dx) % 3; dkr_set_sync_mode(g_set.sync); g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_RATE) {
            g_set.fps60 = !g_set.fps60; fps_apply(); g_dirty = 1;
            msr_receipt("menu: frame rate %s", g_set.fps60 ? "60 (in-between frames)" : "30");
        }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_DRS) {
            g_set.drs = !g_set.drs; g_dirty = 1;
            msr_receipt("menu: automatic resolution %s", g_set.drs ? "on" : "off");
        }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_HD) {
            extern volatile int dkr_hd_on;
            g_set.hd = !g_set.hd; dkr_hd_on = g_set.hd; g_dirty = 1;
            msr_receipt("menu: HD textures %s", g_set.hd ? "on" : "off");
        }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_WIDE) { g_set.wide = !g_set.wide; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_AA) { g_set.aa = !g_set.aa; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_SMOOTH) { g_set.smooth_tex = !g_set.smooth_tex; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_MOTION) { g_set.motion = (g_set.motion + 3 + (dx ? dx : 1)) % 3; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_CAM) { g_set.cam = !g_set.cam; g_dirty = 1; }
        if (cur != ROW_RESTORE) g_bk_armed = 0;
        if (cur == ROW_RESTORE && g_bk_n) {
            if (dx) { g_bk_i = (g_bk_i + g_bk_n + dx) % g_bk_n; g_bk_armed = 0; g_dirty = 1; }
            else if (down & HidNpadButton_A) {
                if (!g_bk_armed) { g_bk_armed = 1; g_dirty = 1; }
                else {
                    snprintf(port_menu_restore_path, sizeof port_menu_restore_path, BK_DIR "/%s", g_bk[g_bk_i]);
                    msr_receipt("menu: restore save backup %s; closing", g_bk[g_bk_i]);
                    port_menu_quit_request = 1;
                    g_bk_armed = 0; g_dirty = 1;
                }
            }
        }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_HUD) { g_set.hud = !g_set.hud; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_CAM_INV) { g_set.cam_inv = !g_set.cam_inv; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_SCHEME) { g_set.scheme = !g_set.scheme; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_MOTION_SENS) { g_set.motion_sens = (g_set.motion_sens + 3 + (dx ? dx : 1)) % 3; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_RUMBLE) { g_set.rumble = !g_set.rumble; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_CH_LIVES) { g_set.cheat_lives = !g_set.cheat_lives; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_CH_COINS) { g_set.cheat_coins = !g_set.cheat_coins; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_CH_JUMP) { g_set.cheat_jump = (g_set.cheat_jump + 3 + (dx ? dx : 1)) % 3; cheats_flags(); g_dirty = 1; }
        if (dx && cur == ROW_CH_ITEM) { g_set.cheat_item = (g_set.cheat_item + 7 + dx) % 7; g_dirty = 1; }
        if ((dx || (down & HidNpadButton_A)) && cur == ROW_FPS) { g_set.show_fps = !g_set.show_fps; g_dirty = 1; }
        if (dx && cur == ROW_CLOCK) { g_set.clock = (g_set.clock + CLOCK_COUNT + dx) % CLOCK_COUNT; clock_apply(); g_dirty = 1; }
        if (down & HidNpadButton_A) {
            if (cur >= ROW_BIND0 && cur < ROW_RESET) { if (!g_set.scheme) { g_wait_bind = cur - ROW_BIND0; g_dirty = 1; } }
            else if (cur == ROW_RESET) { memcpy(g_set.bind, k_bind_default, sizeof g_set.bind); g_dirty = 1; }
            else if (cur == ROW_CLOSE) open_menu(0);
            else if (cur == ROW_CONTROLS) { g_page = 1; g_row = 0; g_dirty = 1; }
            else if (cur == ROW_BACK) { g_page = 0; g_row = page_count() - 2; g_dirty = 1; }   // on Controls...
        } else if ((down & HidNpadButton_B) && g_page) { g_page = 0; g_row = page_count() - 2; g_dirty = 1; }
        else if (down & (HidNpadButton_B | HidNpadButton_Minus)) open_menu(0);
        if (!g_menu_open) minus_used = 1;   // the minus that closed it is not a tap
        return 0;
    }

    {   // right stick click: the next screen layout, or in single screen the touch pointer (on release, and not when the left stick was
        // pressed with it, which is the screenshot; not when a 3DS button is mapped to it)
        static int rs_down, rs_spoiled;
        static unsigned long long rs_since;
        int bound = 0;
        for (int k = 0; k < NBIND; k++) if (g_set.bind[k] == HidNpadButton_StickR) bound = 1;
        if (held & HidNpadButton_StickR) {
            if (!rs_down) { rs_down = 1; rs_spoiled = 0; rs_since = now; }
            if (held & HidNpadButton_StickL) rs_spoiled = 1;
        } else if (rs_down) {
            rs_down = 0;
            if (g_set.layout == LAYOUT_TOP_ONLY) {
                // single screen: holding the stick in (0.4 s) shows or hides the touch pointer
                // (main_nx.c); a quick click, easy to make while moving the stick, does nothing; the
                // layout is changed in the menu there
                if (!rs_spoiled && !bound && now - rs_since >= 400000000ull) {
                    extern volatile int g_ptr_toggle;
                    g_ptr_toggle = 1;
                    msr_receipt("single screen: right stick held, pointer toggled");
                } else if (!rs_spoiled && !bound && g_set.cam) {   // a quick click: the camera straight again
                    extern volatile int msr_cam_recentre;
                    msr_cam_recentre = 1;
                }
            } else if (!rs_spoiled && !bound && g_set.cam) {   // other layouts with the stick camera on: the camera straight again
                extern volatile int msr_cam_recentre;
                msr_cam_recentre = 1;
            } else if (!rs_spoiled && !bound) {
                g_set.layout = (g_set.layout + 1) % LAYOUT_COUNT;
                save();
                msr_receipt("menu: screen layout %s (right stick click)", k_layout_names[g_set.layout]);
            }
        }
    }

    // hold minus half a second: the menu; a shorter tap reaches the game as Select (when Select is
    // on minus). ZL + ZR + minus is the frame capture, not the menu. Single-screen mode: a tap of
    // minus or plus pauses the game (its Start) and shows the bottom screen (the map); another tap
    // of either goes back the same way.
    int single = g_set.layout == LAYOUT_TOP_ONLY;
    static unsigned long long start_until;
    if (single && (down & HidNpadButton_Plus)) start_until = now + 100000000ull;
    int minus = (held & HidNpadButton_Minus) != 0;
    int capture_combo = (held & HidNpadButton_ZL) && (held & HidNpadButton_ZR);
    if (minus) {
        if (!minus_since) { minus_since = now; if (!(down & HidNpadButton_Minus)) minus_used = 1; }
        if (!minus_used && !capture_combo && now - minus_since >= 500000000ull) {
            minus_used = 1;
            open_menu(1);
            return 0;
        }
    } else {
        if (minus_since && !minus_used && now - minus_since < 500000000ull) {
            // single-screen mode: the tap is the game's Start (its pause menu, which brings the bottom
            // screen up by itself, main_nx.c); otherwise Select
            if (g_set.scheme) g_beam_request = 1;   // Switch scheme: the stored item
            else if (single) start_until = now + 100000000ull;
            else select_until = now + 100000000ull;
        }
        minus_since = 0;
        minus_used = 0;
    }
    u32 b = 0;
    if (g_set.scheme) {
        // Nintendo Switch scheme (as the Switch's own 3D Mario games): the left stick or the D-pad
        // moves (main_nx.c turns the D-pad into the Circle Pad), the right stick is the camera, A
        // or B jumps, X or Y dashes, any shoulder button crouches (ground pound in the air), plus
        // pauses, a tap of minus uses the stored item. The 3DS's D-pad (its camera) is not sent.
        if (held & HidNpadButton_A) b |= 1u << B3_A;
        if (held & HidNpadButton_B) b |= 1u << B3_B;
        if (held & HidNpadButton_X) b |= 1u << B3_X;
        if (held & HidNpadButton_Y) b |= 1u << B3_Y;
        if (held & (HidNpadButton_L | HidNpadButton_ZL)) b |= 1u << B3_L;
        if (held & (HidNpadButton_R | HidNpadButton_ZR)) b |= 1u << B3_R;
        if (down & HidNpadButton_Plus) start_until = now + 100000000ull;
        if (now < start_until) b |= 1u << B3_START;
        return b;
    }
    for (int k = 0; k < NBIND; k++) {
        u64 sb = g_set.bind[k];
        if (k_bind_bits[k] < 0) { if (down & sb) g_beam_request = 1; continue; }   // Item box
        if (single && (sb == HidNpadButton_Minus || sb == HidNpadButton_Plus)) continue;   // the map buttons there
        if (sb == HidNpadButton_Minus) { if (now < select_until) b |= 1u << k_bind_bits[k]; }
        else if (held & sb) b |= 1u << k_bind_bits[k];
    }
    if (now < start_until) b |= 1u << B3_START;
    if (held & HidNpadButton_Right) b |= 1 << 4;
    if (held & HidNpadButton_Left) b |= 1 << 5;
    if (held & HidNpadButton_Up) b |= 1 << 6;
    if (held & HidNpadButton_Down) b |= 1 << 7;
    return b;
}

// ---- layouts -------------------------------------------------------------------------------------------
void port_menu_layout(Rect* t, Rect* b) {
    switch (g_set.layout) {
    default:
    case LAYOUT_BIG_SMALL: *t = (Rect){0, 72, 960, 576}; *b = (Rect){960, 240, 320, 240}; break;   // 2.4x and 1x
    case LAYOUT_SIDE: *t = (Rect){0, 147, 711, 427}; *b = (Rect){711, 147, 569, 427}; break;       // both 1.78x
    case LAYOUT_STACKED: *t = (Rect){340, 0, 600, 360}; *b = (Rect){400, 360, 480, 360}; break;    // both 1.5x
    case LAYOUT_TOP_ONLY:   // 3x, the top screen or (map view) the bottom one
        if (g_map_view || g_auto_bottom || g_ptr_view) { *t = (Rect){0, 0, 0, 0}; *b = (Rect){160, 0, 960, 720}; }
        else if (g_set.wide) { *t = (Rect){0, 0, 1280, 720}; *b = (Rect){0, 0, 0, 0}; }   // widescreen: the picture is 16/15 wider than it looks (dk_pica.c dkr_wide)
        else { *t = (Rect){40, 0, 1200, 720}; *b = (Rect){0, 0, 0, 0}; }
        break;
    }
}

// ---- frame counter -------------------------------------------------------------------------------------
static u32 g_fps_px[FPS_W * FPS_H];
const u32* port_menu_fps(int fps10) {
    static int last = -1;
    if (fps10 == last) return 0;
    last = fps10;
    for (int i = 0; i < FPS_W * FPS_H; i++) g_fps_px[i] = RGBA(0, 0, 0);
    char t[32];
    snprintf(t, sizeof t, "%2d.%d fps", fps10 / 10, fps10 % 10);
    text_to(g_fps_px, FPS_W, FPS_H, 4, 4, t, fps10 >= 290 ? RGBA(120, 255, 140) : fps10 >= 200 ? RGBA(255, 220, 90) : RGBA(255, 110, 90));
    return g_fps_px;
}
