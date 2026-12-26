// SM3DL-nx (from MSR-nx): the port menu. Hold minus (half a second) to open it; a short tap of minus still reaches
// the game as Select. Up/down picks a row, left/right changes it, A confirms, B or minus closes.
// Button mapping: pick a 3DS button, press A, then the Switch button for it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <math.h>
#include <switch.h>
#include "port_menu.h"
#include "../probe/player_picker.h"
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

enum { ROW_LAYOUT, ROW_WIDE, ROW_SCALE, ROW_DRS, ROW_AA, ROW_HD, ROW_MOTION, ROW_MOTION_SENS, ROW_RUMBLE, ROW_CAM, ROW_CAM_INV, ROW_SCHEME, ROW_SMOOTH, ROW_HUD, ROW_RATE, ROW_CLOCK, ROW_GPU, ROW_FPS, ROW_SYNC, ROW_COPIES, ROW_CH_LIVES, ROW_CH_COINS, ROW_CH_JUMP, ROW_CH_ITEM, ROW_RESTORE, ROW_BIND0, ROW_RESET = ROW_BIND0 + NBIND, ROW_CLOSE, ROW_CONTROLS, ROW_DISPLAY, ROW_PERF, ROW_CHEATS, ROW_BACK, NROWS };
// Pages, as the quick menus of the user's other ports (Shaolin Monks NX, mk9-nx): a short main page
// whose rows open the others. Each lists its rows in order; a negative entry is a gap before the
// next row.
#define GAP (-1)
enum { PG_MAIN, PG_CTRL, PG_DISPLAY, PG_PERF, PG_CHEATS, NPAGES };
static const int k_page_main[] = {ROW_CLOSE, ROW_DISPLAY, ROW_PERF, ROW_CONTROLS, ROW_CHEATS, ROW_RESTORE, ROW_FPS};
static const int k_page_ctrl[] = {ROW_SCHEME, ROW_CAM, ROW_CAM_INV, ROW_MOTION, ROW_MOTION_SENS, ROW_RUMBLE, GAP, ROW_BIND0, ROW_BIND0 + 1, ROW_BIND0 + 2, ROW_BIND0 + 3, ROW_BIND0 + 4, ROW_BIND0 + 5,
                                  ROW_BIND0 + 6, ROW_BIND0 + 7, ROW_BIND0 + 8, GAP, ROW_RESET, ROW_BACK};
static const int k_page_display[] = {ROW_LAYOUT, ROW_WIDE, ROW_HUD, ROW_SCALE, ROW_DRS, ROW_AA, ROW_SMOOTH, ROW_HD, ROW_RATE, ROW_BACK};
static const int k_page_perf[] = {ROW_CLOCK, ROW_GPU, ROW_SYNC, ROW_COPIES, ROW_BACK};
static const int k_page_cheats[] = {ROW_CH_LIVES, ROW_CH_COINS, ROW_CH_JUMP, ROW_CH_ITEM, ROW_BACK};
static const struct { const int* rows; int n; const char* title; int from; } k_pages[NPAGES] = {
    {k_page_main, sizeof k_page_main / sizeof(int), "Quick Menu", 0},
    {k_page_ctrl, sizeof k_page_ctrl / sizeof(int), "Controls", ROW_CONTROLS},
    {k_page_display, sizeof k_page_display / sizeof(int), "Display", ROW_DISPLAY},
    {k_page_perf, sizeof k_page_perf / sizeof(int), "Performance", ROW_PERF},
    {k_page_cheats, sizeof k_page_cheats / sizeof(int), "Cheats", ROW_CHEATS},
};
static int g_page;   // PG_*
static const int* page_rows(int* n) { *n = k_pages[g_page].n; return k_pages[g_page].rows; }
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
// Test option: cpu_mhz.txt in the game folder holds a CPU clock in MHz, set at start and kept
// whatever the menu says (an overclock service may hold the clock above stock on its own).
static u32 g_cpu_test;
static void clock_apply(void) {
    if (!clk_open()) return;
    u32 hz = g_cpu_test ? g_cpu_test : g_set.clock == CLOCK_BOOST ? 1785000000u : 1020000000u;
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
    u32 want = g_cpu_test ? g_cpu_test : g_set.clock == CLOCK_BOOST ? 1785000000u : 0;
    if (want) { clkrstGetClockRate(&g_cpu, &now); if (now != want) clkrstSetClockRate(&g_cpu, want); }
}
// The test clock checked on every pass of the main loop; how often it had to be set again.
unsigned port_menu_clock_test(void) {
    static unsigned again;
    if (g_clk_ok != 1 || !g_cpu_test) return 0;
    u32 now = 0;
    clkrstGetClockRate(&g_cpu, &now);
    if (now != g_cpu_test) { clkrstSetClockRate(&g_cpu, g_cpu_test); again++; }
    return again;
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
    g_set.layout = LAYOUT_TOP_ONLY;   // Single screen by default (user 12-07); a settings file keeps its own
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
    { FILE* t = fopen("sdmc:/switch/sm3dl/cpu_mhz.txt", "r"); unsigned m = 0;
      if (t) { if (fscanf(t, "%u", &m) == 1 && m >= 600 && m <= 1785) g_cpu_test = m * 1000000u; fclose(t); } }
    if (g_set.clock != CLOCK_STOCK || g_cpu_test) clock_apply();
    if (g_set.gpu) gpu_apply();
}

// ---- drawing ----------------------------------------------------------------------------------------
// The look of the user's other ports' quick menus (mk9-nx's mk9_quick_menu.cpp, from Shaolin Monks
// NX's): a see-through rounded window in the middle of a dimmed picture, the Switch's system font,
// a centred title, rows with their value at the right and the chosen one on a bar, hints below.
// Those are drawn with Dear ImGui; here the same layout and colours are drawn into the panel's
// pixels (straight alpha), which main_nx.c draws blended over the output.
#include <ft2build.h>
#include FT_FREETYPE_H
#define COL(r, g, b, a) (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
#define RGBA(r, g, b) COL(r, g, b, 255)
enum { C_WINDOW = COL(44, 10, 8, 248), C_BORDER = COL(235, 120, 40, 255), C_BAR = COL(150, 45, 20, 245), C_TEXT = COL(255, 255, 255, 255),
       C_HINT = COL(200, 185, 170, 255), C_ON = COL(140, 235, 150, 255), C_OFF = COL(170, 150, 140, 255), C_SEP = COL(110, 110, 128, 128),
       C_FPS = COL(140, 235, 255, 255) };
#define FONT_PX 22   // the line's height, as ImGui counts a font's size

typedef struct { u32* px; int w, h; } Canvas;
// a pixel of colour c with coverage cov (0 to 1) over what is there
static void px_over(Canvas* cv, int x, int y, u32 c, float cov) {
    if (x < 0 || y < 0 || x >= cv->w || y >= cv->h || cov <= 0) return;
    u32* d = &cv->px[y * cv->w + x];
    float sa = (c >> 24) / 255.f * (cov > 1 ? 1 : cov), da = (*d >> 24) / 255.f, oa = sa + da * (1 - sa);
    if (oa <= 0) return;
    u32 o = (u32)(oa * 255.f + 0.5f) << 24;
    for (int k = 0; k < 24; k += 8) {
        float v = (((c >> k) & 255) * sa + ((*d >> k) & 255) * da * (1 - sa)) / oa;
        o |= (u32)(v + 0.5f) << k;
    }
    *d = o;
}
// how much of pixel (i, j) a rectangle with rounded corners covers (radius 0: square), 0 to 1
static float rr_cov(int i, int j, float x, float y, float w, float h, float rad) {
    float cx = i + 0.5f, cy = j + 0.5f, cov;
    float qx = cx < x + rad ? x + rad - cx : cx > x + w - rad ? cx - (x + w - rad) : 0;
    float qy = cy < y + rad ? y + rad - cy : cy > y + h - rad ? cy - (y + h - rad) : 0;
    if (rad > 0 && qx > 0 && qy > 0) cov = rad + 0.5f - sqrtf(qx * qx + qy * qy);
    else {
        float ex = cx - x < x + w - cx ? cx - x : x + w - cx, ey = cy - y < y + h - cy ? cy - y : y + h - cy;
        cov = (ex < ey ? ex : ey) + 0.5f;
    }
    return cov < 0 ? 0 : cov > 1 ? 1 : cov;
}
// a filled rectangle with rounded corners; with a border colour, its outer pixel in that colour
static void rrect(Canvas* cv, float x, float y, float w, float h, float rad, u32 c, u32 border) {
    for (int j = (int)y; j < (int)(y + h + 1); j++)
        for (int i = (int)x; i < (int)(x + w + 1); i++) {
            float co = rr_cov(i, j, x, y, w, h, rad);
            if (co <= 0) continue;
            if (!border) { px_over(cv, i, j, c, co); continue; }
            float ci = rr_cov(i, j, x + 1, y + 1, w - 2, h - 2, rad - 1);
            if (ci > 0) px_over(cv, i, j, c, ci);
            if (co - ci > 0) px_over(cv, i, j, border, co - ci);
        }
}

// The system font (the HOME Menu's), through FreeType; libnx's console font when it is not there.
static FT_Library g_ft;
static FT_Face g_face;
static int g_font_tried, g_asc = 17;
static int font_ok(void) {
    if (!g_font_tried) {
        g_font_tried = 1;
        PlFontData fd;
        if (R_SUCCEEDED(plInitialize(PlServiceType_User)) && R_SUCCEEDED(plGetSharedFontByType(&fd, PlSharedFontType_Standard)) && fd.address &&
            !FT_Init_FreeType(&g_ft) && !FT_New_Memory_Face(g_ft, (const FT_Byte*)fd.address, (FT_Long)fd.size, 0, &g_face)) {
            // ImGui's size is the line's height (ascent to descent); FreeType's is the em square
            float line = (float)(g_face->ascender - g_face->descender) / g_face->units_per_EM;
            float em = FONT_PX / (line > 0.5f ? line : 1.2f);
            FT_Set_Char_Size(g_face, 0, (FT_F26Dot6)(em * 64), 72, 72);
            g_asc = (int)(g_face->size->metrics.ascender / 64);
        } else g_face = 0;
        msr_receipt("menu: font: %s", g_face ? "the system font" : "the console font");
    }
    return g_face != 0;
}
static int text_w(const char* s) {
    if (!font_ok()) return 16 * (int)strlen(s);
    int w = 0;
    for (; *s; s++) if (!FT_Load_Char(g_face, (u8)*s, FT_LOAD_DEFAULT)) w += (int)(g_face->glyph->advance.x >> 6);
    return w;
}
// text with its top left at (x, y); the line is FONT_PX high
static void text_cv(Canvas* cv, int x, int y, const char* s, u32 c) {
    if (!font_ok()) {   // libnx's console font: 256 glyphs of 16x16, one u16 per row, bit 15 the left pixel
        const u16* font = (const u16*)consoleGetDefault()->font.gfx;
        for (; *s; s++, x += 16) {
            const u16* g = font + 16 * (u8)*s;
            for (int r = 0; r < 16; r++)
                for (int b = 0; b < 16; b++)
                    if ((g[r] >> (15 - b)) & 1) px_over(cv, x + b, y + 3 + r, c, 1);
        }
        return;
    }
    for (; *s; s++) {
        if (FT_Load_Char(g_face, (u8)*s, FT_LOAD_RENDER)) continue;
        FT_GlyphSlot g = g_face->glyph;
        for (unsigned r = 0; r < g->bitmap.rows; r++)
            for (unsigned b = 0; b < g->bitmap.width; b++) {
                u8 v = g->bitmap.buffer[r * g->bitmap.pitch + b];
                if (v) px_over(cv, x + g->bitmap_left + (int)b, y + g_asc - g->bitmap_top + (int)r, c, v / 255.f);
            }
        x += (int)(g->advance.x >> 6);
    }
}

static const char* row_text(int r, char* v, size_t vn, u32* vc) {
    const char* label = "";
    v[0] = 0;
#define VAL(...) snprintf(v, vn, __VA_ARGS__)
#define ONOFF(on) do { VAL("%s", (on) ? "ON" : "off"); *vc = (on) ? C_ON : C_OFF; } while (0)
    if (r == ROW_LAYOUT) { label = "Screen layout"; VAL("<  %s  >", k_layout_names[g_set.layout]); }
    else if (r == ROW_CLOCK) { label = "CPU clock"; VAL("<  %s  >", k_clock_names[g_set.clock]); }
    else if (r == ROW_GPU) { label = "GPU clock"; VAL("<  %s  >", k_gpu_names[g_set.gpu]); }
    else if (r == ROW_SYNC) { static const char* sn[3] = {"Safe", "Fewer waits", "Lean"}; label = "GPU sync"; VAL("<  %s  >", sn[g_set.sync]); }
    else if (r == ROW_SCALE) { label = "3D screen resolution"; VAL("<  %s%s  >", k_scale_name[g_set.scale], g_set.scale == 0 ? " (native)" : ""); }
    else if (r == ROW_DRS) { label = "Lower it when the GPU is busy"; ONOFF(g_set.drs); }
    else if (r == ROW_HD) { extern int texpack_loaded(void); label = "HD textures"; if (!texpack_loaded()) { VAL("no pack"); *vc = C_OFF; } else ONOFF(g_set.hd); }
    else if (r == ROW_WIDE) { label = "Widescreen (single screen)"; VAL("<  %s  >", g_set.wide ? "On (16:9)" : "Off (5:3)"); }
    else if (r == ROW_SMOOTH) { label = "Smooth textures"; ONOFF(g_set.smooth_tex); }
    else if (r == ROW_AA) { label = "Smooth edges (FXAA)"; ONOFF(g_set.aa); }
    else if (r == ROW_MOTION) { static const char* mn[3] = {"Off", "On", "On, inverted"}; label = "Motion controls (tilt)"; VAL("<  %s  >", mn[g_set.motion]); }
    else if (r == ROW_CAM) { label = "Camera on the right stick"; ONOFF(g_set.cam); }
    else if (r == ROW_HUD) { label = "Corner HUD (single screen)"; ONOFF(g_set.hud); }
    else if (r == ROW_CAM_INV) { label = "Camera direction"; VAL("<  %s  >", g_set.cam_inv ? "Reversed" : "Normal"); }
    else if (r == ROW_MOTION_SENS) { static const char* sn[3] = {"Low", "Medium", "High"}; label = "Motion sensitivity"; VAL("<  %s  >", sn[g_set.motion_sens % 3]); }
    else if (r == ROW_SCHEME) { label = "Control scheme"; VAL("<  %s  >", g_set.scheme ? "Nintendo Switch" : "3DS original"); }
    else if (r == ROW_RUMBLE) { label = "Rumble"; ONOFF(g_set.rumble); }
    else if (r == ROW_CH_LIVES) { label = "Infinite lives"; ONOFF(g_set.cheat_lives); }
    else if (r == ROW_CH_COINS) { label = "Infinite coins"; ONOFF(g_set.cheat_coins); }
    else if (r == ROW_CH_JUMP) { label = "Moon jump (hold B)"; VAL("<  %s  >", k_jump_names[g_set.cheat_jump]); if (!g_set.cheat_jump) *vc = C_OFF; }
    else if (r == ROW_CH_ITEM) { label = "Item box"; VAL("<  %s  >", k_item_names[g_set.cheat_item]); if (!g_set.cheat_item) *vc = C_OFF; }
    else if (r == ROW_COPIES) { label = "Copies"; VAL("<  %s  >", g_set.copies ? "Through VRAM" : "From images"); }
    else if (r == ROW_RATE) { label = "Frame rate"; VAL("<  %s  >", g_set.fps60 ? "60 (in-between frames)" : "30 (the game's own)"); }
    else if (r == ROW_FPS) { label = "Show FPS"; VAL("<  %s  >", g_set.show_fps ? "On" : "Off"); }
    else if (r == ROW_RESTORE) {
        label = "Restore save backup";
        if (!g_bk_n) { VAL("none yet"); *vc = C_OFF; }
        else if (g_bk_armed) { VAL("A again: restore and close"); *vc = C_ON; }
        else { const char* q = g_bk[g_bk_i] + 9;   // YYYYMMDD-HHMMSS
               VAL("<  %.4s-%.2s-%.2s %.2s:%.2s  >", q, q + 4, q + 6, q + 9, q + 11); }
    }
    else if (r >= ROW_BIND0 && r < ROW_RESET) {
        int k = r - ROW_BIND0;
        label = k_bind_names[k];
        // the Switch scheme's buttons are fixed (port_menu_buttons): shown, not changed here
        static const char* k_sw_scheme[NBIND] = {"A", "B", "X", "Y", "L or ZL", "R or ZR", "Plus", "-", "Minus (tap)"};
        if (g_set.scheme) { VAL("%s", k_sw_scheme[k]); *vc = C_OFF; }
        else if (g_wait_bind == k) { VAL("press a Switch button..."); *vc = C_ON; }
        else VAL("%s", sw_name(g_set.bind[k]));
    } else if (r == ROW_RESET) label = "Reset button mapping";
    else if (r == ROW_CONTROLS) { label = "Controls"; VAL(">"); }
    else if (r == ROW_DISPLAY) { label = "Display"; VAL(">"); }
    else if (r == ROW_PERF) { label = "Performance"; VAL(">"); }
    else if (r == ROW_CHEATS) { label = "Cheats"; VAL(">"); }
    else if (r == ROW_BACK) label = "Back";
    else label = "Resume game";
#undef VAL
#undef ONOFF
    return label;
}

static void centred(Canvas* cv, int y, const char* s, u32 c) { text_cv(cv, (cv->w - text_w(s)) / 2, y, s, c); }

static void draw(void) {
    Canvas cv = {g_panel, PANEL_W, PANEL_H};
    memset(g_panel, 0, sizeof g_panel);
    const int padx = 22, pady = 16, sp = 6, gap = 10;
    int npr, nrow = 0, ngap = 0;
    const int* prow = page_rows(&npr);
    for (int i = 0; i < npr; i++) { if (prow[i] == GAP) ngap++; else nrow++; }
    int fixed = pady + FONT_PX + sp + 1 + sp + ngap * gap + 1 + sp + FONT_PX + sp + FONT_PX + pady;
    int rowh = 32;   // a long page's rows are a little lower, so the window stays on the screen
    while (rowh > FONT_PX + 2 && fixed + nrow * (rowh + sp) > PANEL_H) rowh--;
    int H = fixed + nrow * (rowh + sp), y0 = (PANEL_H - H) / 2;
    rrect(&cv, 0, y0, PANEL_W, H, 12, C_WINDOW, C_BORDER);
    int y = y0 + pady;
    centred(&cv, y, k_pages[g_page].title, C_TEXT);
    y += FONT_PX + sp;
    rrect(&cv, padx, y, PANEL_W - 2 * padx, 1, 0, C_SEP, 0);
    y += 1 + sp;
    for (int pi = 0, si = 0; pi < npr; pi++) {
        if (prow[pi] == GAP) { y += gap; continue; }
        int sel = si++ == g_row;
        if (sel) rrect(&cv, padx - 4, y, PANEL_W - 2 * padx + 8, rowh, 0, C_BAR, 0);
        char v[64];
        u32 vc = C_TEXT;
        const char* label = row_text(prow[pi], v, sizeof v, &vc);
        int ty = y + (rowh - FONT_PX) / 2;
        text_cv(&cv, padx, ty, label, C_TEXT);
        if (v[0]) text_cv(&cv, PANEL_W - padx - text_w(v), ty, v, vc);
        y += rowh + sp;
    }
    rrect(&cv, padx, y, PANEL_W - 2 * padx, 1, 0, C_SEP, 0);
    y += 1 + sp;
    centred(&cv, y, g_page == PG_MAIN ? "D-Pad  Move      A  Select      B  Close" : "D-Pad  Move      A  Change      B  Back", C_HINT);
    y += FONT_PX + sp;
    centred(&cv, y, "Hold Minus  Open      Minus  Close", C_HINT);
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
    if (open) { g_page = PG_MAIN; g_row = 0; backups_scan(); }
    g_wait_bind = -1;
    g_dirty = 1;
    msr_receipt("menu: %s", open ? "opened (game paused)" : "closed");
    if (!open) save();
}

// back to the main page, on the row that opened this one
static void page_back(void) {
    int from = k_pages[g_page].from;
    g_page = PG_MAIN; g_row = 0;
    for (int i = 0; i < k_pages[PG_MAIN].n; i++) if (k_page_main[i] == from) g_row = i;
    g_dirty = 1;
}

static u32 switch_action_buttons(u64 held) {
    u32 bits = 0;
    if (held & HidNpadButton_A) bits |= 1u << B3_A;
    if (held & HidNpadButton_B) bits |= 1u << B3_B;
    if (held & HidNpadButton_X) bits |= 1u << B3_X;
    if (held & HidNpadButton_Y) bits |= 1u << B3_Y;
    if (held & (HidNpadButton_L | HidNpadButton_ZL)) bits |= 1u << B3_L;
    if (held & (HidNpadButton_R | HidNpadButton_ZR)) bits |= 1u << B3_R;
    return bits;
}

u32 port_menu_player_two_actions(u64 held) {
    if (g_set.scheme) return switch_action_buttons(held);
    u32 bits = 0;
    for (int i = 0; i < NBIND; i++) {
        int button = k_bind_bits[i];
        if (button >= 0 && button != B3_START && button != B3_SELECT && (held & g_set.bind[i]))
            bits |= 1u << button;
    }
    return bits;
}

int port_menu_player_two_reserve(u64 held, int active) {
    static u64 previous, minus_since;
    u64 pressed = held & ~previous;
    u64 released = previous & ~held;
    previous = held;
    if (!active) {
        minus_since = 0;
        return 0;
    }
    if (!g_set.scheme) return (pressed & g_set.bind[NBIND - 1]) != 0;

    u64 now = armTicksToNs(armGetSystemTick());
    if (pressed & HidNpadButton_Minus) minus_since = now;
    if (!(released & HidNpadButton_Minus)) return 0;
    int tap = minus_since && now - minus_since < 500000000ull;
    minus_since = 0;
    return tap;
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
            else if (cur == ROW_CONTROLS || cur == ROW_DISPLAY || cur == ROW_PERF || cur == ROW_CHEATS) {
                for (int pg = 1; pg < NPAGES; pg++) if (k_pages[pg].from == cur) g_page = pg;
                g_row = 0; g_dirty = 1;
            }
            else if (cur == ROW_BACK) page_back();
        } else if ((down & HidNpadButton_B) && g_page) page_back();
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
        b = switch_action_buttons(held);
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
        if (g_map_view || g_auto_bottom || g_ptr_view || msr_player_picker_selection()) { *t = (Rect){0, 0, 0, 0}; *b = (Rect){160, 0, 960, 720}; }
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
    Canvas cv = {g_fps_px, FPS_W, FPS_H};
    memset(g_fps_px, 0, sizeof g_fps_px);
    char t[32];
    snprintf(t, sizeof t, "%d.%d FPS", fps10 / 10, fps10 % 10);
    int w = text_w(t) + 12;   // the other ports' counter: light blue on a dark see-through pill, right-aligned here
    if (w > FPS_W) w = FPS_W;
    rrect(&cv, FPS_W - w, 0, w, FPS_H, 5, COL(0, 0, 0, 150), 0);
    text_cv(&cv, FPS_W - w + 6, (FPS_H - FONT_PX) / 2, t, C_FPS);
    return g_fps_px;
}
