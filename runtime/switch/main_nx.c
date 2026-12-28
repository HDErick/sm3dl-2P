// MSR-nx: the Switch platform layer. Boots the game's translated code on its own threads, shows
// the two 3DS screens with deko3d, plays the DSP mix through audout and feeds the Joy-Cons to hid.
//
// Bring-up version: the 3DS GPU work is drawn by the reference renderer on the CPU (correct but
// slow); the deko3d PICA renderer replaces it next. Files live in sdmc:/switch/msr/.
#include <deko3d.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <switch.h>
#include "boot.h"
#define MSR_VERSION "1.0.1"
#include "frame_plan.h"
#include "bottom_screen.h"
#include "audio_stretch.h"
#include "msr_cpu.h"
#include "msr_log.h"
#include "msr_mem.h"
#include "sched.h"
#include "port_menu.h"
#include "../probe/player_picker.h"
#include "../probe/coop_hud.h"
#include "dk_shaders.h"   // generated (tools/switch/mkshaders.py): hud_vsh, hud_fsh

#include <dirent.h>
#include <unistd.h>
typedef DIR DirHandle;   // DIR is the folder below from here on
#define DIR "sdmc:/switch/sm3dl"

void msr_run(Cpu* c, u32 entry, u32 stop);
const char* msr_trace_ring[64];
unsigned msr_trace_pos;
void msr_dump_trace(void) {}

extern int msr_full_log;
extern int sched_realtime;
extern u64 msr_time_limit_ns;
// The console's local date and time in ms since 1900-01-01 (the 3DS shared page's clock), or 0.
u64 msr_nx_local_ms1900(void) {
    u64 posix = 0; TimeCalendarTime ct; TimeCalendarAdditionalInfo ai;
    if (R_FAILED(timeGetCurrentTime(TimeType_LocalSystemClock, &posix)) ||
        R_FAILED(timeToCalendarTimeWithMyRule(posix, &ct, &ai)) || ct.year < 2000 || ct.year >= 2100) return 0;
    static const u16 cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    u64 y = ct.year, days = 0;
    for (u64 k = 1900; k < y; k++) days += (k % 4 == 0 && (k % 100 != 0 || k % 400 == 0)) ? 366 : 365;
    days += cum[(ct.month - 1) % 12] + (ct.day - 1);
    if (ct.month > 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) days++;
    return ((days * 24 + ct.hour) * 60 + ct.minute) * 60000ull + ct.second * 1000ull;
}
extern unsigned msr_svc_limit;
extern char msr_save_dir[512];
extern u32 msr_buttons;
extern s16 msr_circle_x, msr_circle_y;
extern int msr_touch_down;
extern u16 msr_touch_x, msr_touch_y;
extern s16 msr_audio_ring[];
extern volatile u32 msr_audio_write;
typedef struct { u32 left, right, stride, format; unsigned swaps; } MsrFramebuffer;
extern MsrFramebuffer msr_fb[2];

// ---- the game ------------------------------------------------------------------------------------

static Cpu* g_main_cpu;
// Thread layout (as Dekopon does): core 0 the main thread (input, present), core 1 the game
// threads, core 2 the shader compiler and the audio thread (above the compiler's priority).
// A thread is moved only to a core the process may use.
void msr_pin_core(int core) {
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || !(mask & (1ull << core))) return;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
}
extern int msr_game_core;
static int g_cores_on = 1;
static void* game_main(void* arg) {
    (void)arg;
    if (msr_game_core >= 0) msr_pin_core(msr_game_core);
    msr_receipt("threads: game on core %d", svcGetCurrentProcessorNumber());
    void sched_enter_main(void);
    sched_enter_main();
    msr_run(g_main_cpu, MSR_CODE_BASE, 0xFFFFFFF0u);
    msr_receipt("the game's entry function returned");
    msr_log_close();
    exit(0);
    return 0;
}

// ---- display ---------------------------------------------------------------------------------------

#define FB_W 1280
#define FB_H 720
static DkDevice g_dev;
static DkQueue g_queue, g_pqueue;
static DkSwapchain g_swap;
// Our own window (libnx's default window does the same, but keeps its display to itself): the
// display handle gives the vsync event for the VBlank lock. libnx's default_window.c is replaced
// whole (__nx_win_init, __nx_win_exit, nwindowGetDefault), so it does not open the display first.
static ViDisplay g_vdisp;
static ViLayer g_vlayer;
static NWindow g_vwin;
static int g_vdisp_ok;
// libnx calls these at start and exit for its default window; ours replace them (so libnx's
// default window, which would hold the display, is not linked) and own_window sets ours up.
void __nx_win_init(void) {}
void __nx_win_exit(void) {
    if (!g_vdisp_ok) return;
    nwindowClose(&g_vwin);
    viCloseLayer(&g_vlayer);
    viCloseDisplay(&g_vdisp);
    viExit();
}
static NWindow* own_window(void) {
    Result rc = viInitialize(ViServiceType_Default);
    if (R_SUCCEEDED(rc)) rc = viOpenDefaultDisplay(&g_vdisp);
    if (R_SUCCEEDED(rc)) { g_vdisp_ok = 1; rc = viCreateLayer(&g_vdisp, &g_vlayer); }
    if (R_SUCCEEDED(rc)) rc = viSetLayerScalingMode(&g_vlayer, ViScalingMode_FitToLayer);
    if (R_SUCCEEDED(rc)) rc = nwindowCreateFromLayer(&g_vwin, &g_vlayer);
    if (R_SUCCEEDED(rc)) rc = nwindowSetDimensions(&g_vwin, FB_W, FB_H);
    if (R_FAILED(rc)) fatalThrow(rc);
    return &g_vwin;
}
// libnx's console (linked, though not used) asks for the default window: ours.
NWindow* nwindowGetDefault(void) { return g_vdisp_ok ? &g_vwin : own_window(); }
static DkMemBlock g_fb_mem, g_cmd_mem, g_tex_mem, g_up_mem, g_panel_mem, g_fps_mem;
static DkImage g_fb[2], g_scr[2], g_panel_img, g_fps_img, g_coop_atlas;
static DkMemBlock g_coop_atlas_mem;
enum { COOP_ATLAS_W = 128, COOP_ATLAS_H = 64, COOP_ATLAS_UPLOAD = 0xB0000 };
// single-screen HUD: its shaders, a uniform block, and the bottom screen's descriptors
static DkMemBlock g_hud_code, g_hud_data;
static DkShader g_hud_vsh, g_hud_fsh, g_aa_fsh;
static DkCmdBuf g_cmd;
static u32* g_upload;   // CPU-visible staging: top 400x240 then bottom 320x240, RGBA8
static Mutex g_qlock;   // the game's renderer and the presenter share the queue
void dkr_init(DkDevice dev, DkQueue q, Mutex* qlock);

static void swapchain_init(void) {
    DkImage const* list[2] = {&g_fb[0], &g_fb[1]};
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, g_dev, nwindowGetDefault(), list, 2);
    g_swap = dkSwapchainCreate(&sm);
}

static void display_init(void) {
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginLowerLeft;   // the PICA's conventions
    g_dev = dkDeviceCreate(&dm);

    DkImageLayoutMaker lm;
    DkImageLayout fbl;
    dkImageLayoutMakerDefaults(&lm, g_dev);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = FB_W;
    lm.dimensions[1] = FB_H;
    dkImageLayoutInitialize(&fbl, &lm);
    u32 fsz = (u32)dkImageLayoutGetSize(&fbl), falign = dkImageLayoutGetAlignment(&fbl);
    fsz = (fsz + falign - 1) & ~(falign - 1);
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, g_dev, (2 * fsz + 0xFFFF) & ~0xFFFFu);
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    g_fb_mem = dkMemBlockCreate(&mm);
    for (int k = 0; k < 2; k++) dkImageInitialize(&g_fb[k], &fbl, g_fb_mem, k * fsz);

    // the two screen images, sources for the scaled blits
    DkImageLayout sl[2];
    u32 off = 0, offs[2];
    for (int k = 0; k < 2; k++) {
        dkImageLayoutMakerDefaults(&lm, g_dev);
        lm.flags = DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = k ? 320 : 400;
        lm.dimensions[1] = 240;
        dkImageLayoutInitialize(&sl[k], &lm);
        u32 a = dkImageLayoutGetAlignment(&sl[k]);
        off = (off + a - 1) & ~(a - 1);
        offs[k] = off;
        off += (u32)dkImageLayoutGetSize(&sl[k]);
    }
    dkMemBlockMakerDefaults(&mm, g_dev, (off + 0xFFFF) & ~0xFFFFu);
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    g_tex_mem = dkMemBlockCreate(&mm);
    for (int k = 0; k < 2; k++) dkImageInitialize(&g_scr[k], &sl[k], g_tex_mem, offs[k]);

    dkMemBlockMakerDefaults(&mm, g_dev, 0x80000);   // (400 + 320) * 240 * 4 = 691200 > 0x80000? use 1 MiB
    mm.size = 0x100000;
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_up_mem = dkMemBlockCreate(&mm);
    g_upload = (u32*)dkMemBlockGetCpuAddr(g_up_mem);

    // the port menu's panel: CPU-drawn pixels (staging, then an image for the blit)
    {
        DkImageLayout pl;
        dkImageLayoutMakerDefaults(&lm, g_dev);
        lm.flags = DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = PANEL_W;
        lm.dimensions[1] = PANEL_H;
        dkImageLayoutInitialize(&pl, &lm);
        u32 psz = (u32)dkImageLayoutGetSize(&pl), pal = dkImageLayoutGetAlignment(&pl);
        u32 img_off = (PANEL_W * PANEL_H * 4 + pal - 1) & ~(pal - 1);
        dkMemBlockMakerDefaults(&mm, g_dev, (img_off + psz + 0xFFFF) & ~0xFFFFu);
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
        g_panel_mem = dkMemBlockCreate(&mm);
        dkImageInitialize(&g_panel_img, &pl, g_panel_mem, img_off);
        // and the frame counter's
        dkImageLayoutMakerDefaults(&lm, g_dev);
        lm.flags = DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = FPS_W;
        lm.dimensions[1] = FPS_H;
        dkImageLayoutInitialize(&pl, &lm);
        psz = (u32)dkImageLayoutGetSize(&pl);
        pal = dkImageLayoutGetAlignment(&pl);
        img_off = (FPS_W * FPS_H * 4 + pal - 1) & ~(pal - 1);
        dkMemBlockMakerDefaults(&mm, g_dev, (img_off + psz + 0xFFFF) & ~0xFFFFu);
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
        g_fps_mem = dkMemBlockCreate(&mm);
        dkImageInitialize(&g_fps_img, &pl, g_fps_mem, img_off);
    }

    {
        DkImageLayout art;
        dkImageLayoutMakerDefaults(&lm, g_dev);
        lm.flags = DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = COOP_ATLAS_W;
        lm.dimensions[1] = COOP_ATLAS_H;
        dkImageLayoutInitialize(&art, &lm);
        u32 size = (u32)dkImageLayoutGetSize(&art);
        dkMemBlockMakerDefaults(&mm, g_dev, (size + 0xFFFFu) & ~0xFFFFu);
        mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
        g_coop_atlas_mem = dkMemBlockCreate(&mm);
        dkImageInitialize(&g_coop_atlas, &art, g_coop_atlas_mem, 0);
    }

    {   // the single-screen HUD's shaders and data
        u32 vsz = (sizeof hud_vsh_dksh + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
        u32 fsz = (sizeof hud_fsh_dksh + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
        dkMemBlockMakerDefaults(&mm, g_dev, (vsz + fsz + sizeof aa_fsh_dksh + DK_SHADER_CODE_UNUSABLE_SIZE + 0xFFFF) & ~0xFFFFu);
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
        g_hud_code = dkMemBlockCreate(&mm);
        u8* code = (u8*)dkMemBlockGetCpuAddr(g_hud_code);
        memcpy(code, hud_vsh_dksh, sizeof hud_vsh_dksh);
        memcpy(code + vsz, hud_fsh_dksh, sizeof hud_fsh_dksh);
        memcpy(code + vsz + fsz, aa_fsh_dksh, sizeof aa_fsh_dksh);
        DkShaderMaker sm2;
        dkShaderMakerDefaults(&sm2, g_hud_code, 0);
        dkShaderInitialize(&g_hud_vsh, &sm2);
        dkShaderMakerDefaults(&sm2, g_hud_code, vsz);
        dkShaderInitialize(&g_hud_fsh, &sm2);
        dkShaderMakerDefaults(&sm2, g_hud_code, vsz + fsz);
        dkShaderInitialize(&g_aa_fsh, &sm2);
        // 0x000 uniforms (32 bytes), 0x100 image descriptor, 0x200 sampler descriptor
        dkMemBlockMakerDefaults(&mm, g_dev, 0x1000);
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        g_hud_data = dkMemBlockCreate(&mm);
        u8* d = (u8*)dkMemBlockGetCpuAddr(g_hud_data);
        DkImageView iv;
        dkImageViewDefaults(&iv, &g_scr[1]);
        dkImageDescriptorInitialize((DkImageDescriptor*)(d + 0x100), &iv, false, false);
        DkSampler smp;
        dkSamplerDefaults(&smp);   // nearest: the readouts stay as sharp as the game drew them
        dkSamplerDescriptorInitialize((DkSamplerDescriptor*)(d + 0x200), &smp);
        // smooth edges: a linear sampler at 0x220; the top picture's descriptors at 0x140 + 0x20 * swap slot
        smp.magFilter = DkFilter_Linear; smp.minFilter = DkFilter_Linear;
        smp.wrapMode[0] = smp.wrapMode[1] = DkWrapMode_ClampToEdge;
        dkSamplerDescriptorInitialize((DkSamplerDescriptor*)(d + 0x220), &smp);
        // the port menu's window and the frame counter: image descriptors 7 and 4
        dkImageViewDefaults(&iv, &g_panel_img);
        dkImageDescriptorInitialize((DkImageDescriptor*)(d + 0x1E0), &iv, false, false);
        dkImageViewDefaults(&iv, &g_fps_img);
        dkImageDescriptorInitialize((DkImageDescriptor*)(d + 0x180), &iv, false, false);
        dkImageViewDefaults(&iv, &g_coop_atlas);
        dkImageDescriptorInitialize((DkImageDescriptor*)(d + 0x260), &iv, false, false);
    }

    dkMemBlockMakerDefaults(&mm, g_dev, 0x10000);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_cmd_mem = dkMemBlockCreate(&mm);
    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, g_dev);
    g_cmd = dkCmdBufCreate(&cm);
    dkCmdBufAddMemory(g_cmd, g_cmd_mem, 0, 0x10000);

    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, g_dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_Compute;   // the VRAM kernels and the screen conversion are compute work
    // scratch memory for the interpreter vertex shader's spills (43520 bytes per warp); the translated
    // shaders need none, but a configuration missing from the shader pack falls back to it
    qm.perWarpScratchMemorySize = 0xE000;   // the interpreter vertex shader spills 57344 bytes per warp (check the .dksh when it changes)
    g_queue = dkQueueCreate(&qm);
    // the screen output's own queue: high priority, waiting on the renderer's fences (dk_pica.c
    // dkr_wait_latched); present_shared.txt in the port folder puts it back on the renderer's queue
    FILE* f = fopen(DIR "/present_shared.txt", "r");
    if (f) { fclose(f); g_pqueue = g_queue; return; }
    DkQueueMaker pm;
    dkQueueMakerDefaults(&pm, g_dev);
    pm.flags = DkQueueFlags_Graphics | DkQueueFlags_Compute | DkQueueFlags_HighPrio;
    g_pqueue = dkQueueCreate(&pm);
}

// The last bottom-screen picture is stored upside down in the upload buffer.
static u32 bpx(int x, int y) { return g_upload[400 * 240 + (239 - y) * 320 + x]; }
static int g_files_rule;
static int bottom_kind(void) {
    const BottomScreen screen = {g_upload + 400 * 240 + 239 * 320, -320, 0};
    return msr_bottom_kind(&screen, &g_files_rule);
}

// The World map's bottom screen (any layout; console run456, side by side): the world tabs on a
// light neutral strip at the top, the world's coloured panel, the light "Return to HOME Menu" bar
// at the bottom. For the Mario/Luigi button (left stick click on the map).
// (2026-11-24: it used to want the strip at 160,10 neutral, which is World 5's own tab when that is
// open, and a strongly coloured panel, which World 6's light blue and World 7's pink are not: the
// Mario/Luigi click and the L/R tabs did nothing there. Now colour-free: six of the eight tabs grey,
// and one tab's pointer in the panel's colour; on 522 map screenshots from the sweeps, no others.)
static int map_world_tab(void);
static int bottom_is_map(void) {
    if (bottom_kind() != BK_NONE) return 0;
    if (!is_light(bpx(8, 232)) || !is_light(bpx(160, 232)) || !is_light(bpx(300, 232))) return 0;
    int grey = 0;
    for (int k = 0; k < 8; k++) { u32 t = bpx(20 + 40 * k, 10); if (c_min(t) >= 170 && c_max(t) - c_min(t) < 24) grey++; }
    return grey >= 6 && map_world_tab() >= 0;
}

// The World map's world tabs (LayoutData/CourseSelectWorld and ...WorldSP: eight 40-wide tabs,
// BoxW1-8 at 20 + 40 * k, 20 on the bottom screen): the one open is the one whose pointer below it
// (y 44) has the panel's colour (sweep screenshots: within 20 for it, 130 or more for the others).
// -1 when no single tab stands out. The tabs reach the worlds of the row shown (W or S); the pipes
// lead between the rows.
static int map_world_tab(void) {
    u32 pn = bpx(160, 60); int best = -1, bd = 1 << 30, second = 1 << 30;
    for (int k = 0; k < 8; k++) {
        u32 c = bpx(20 + 40 * k, 44);
        int d = abs(PR(c) - PR(pn)) + abs(PG(c) - PG(pn)) + abs(PB(c) - PB(pn));
        if (d < bd) { second = bd; bd = d; best = k; } else if (d < second) second = d;
    }
    return bd <= 60 && second - bd >= 50 ? best : -1;   // (a grey panel: 21 against 97, sweep run s56)
}

// The file select: the file the cursor is on (its dark red corner brackets, 0 to 2; -1 on the back
// button). Each file's options button (copy, erase) is at 24, 37 + 64 * row. Console run461.
static int files_cursor_row(void) {
    for (int k = 0; k < 3; k++) {
        int n = 0;
        for (int y = 12 + 64 * k; y < 28 + 64 * k; y++)
            for (int x = 52; x < 68; x++) { u32 c = bpx(x, y); if (PR(c) > 70 && PR(c) < 170 && PG(c) < 60 && PB(c) < 60) n++; }
        if (n >= 8) return k;
    }
    return -1;
}

// The Toad House photo album (World 3; console run469 with a finished save): a light beige sheet,
// the page number in white between two yellow arrow buttons (their dark red arrows), "Save to SD
// Card" across the bottom. The pages turn with the D-pad; the save button takes only a touch.
static int bottom_is_album(void) {
    static const int lt[6][2] = {{8, 8}, {312, 8}, {160, 60}, {8, 150}, {312, 150}, {160, 106}};
    for (int k = 0; k < 6; k++) if (!is_light(bpx(lt[k][0], lt[k][1]))) return 0;
    static const int dr[2][2] = {{85, 106}, {233, 106}};
    for (int k = 0; k < 2; k++) { u32 c = bpx(dr[k][0], dr[k][1]); if (!(PR(c) > 70 && PR(c) < 170 && PG(c) < 60 && PB(c) < 60)) return 0; }
    return is_yellow(bpx(300, 214));
}

// The pointer (single-screen mode): the right stick moves it over the bottom screen, which is shown
// while it is in use; ZL touches there. Bottom-screen coordinates.
static float g_ptr_x = 160, g_ptr_y = 120;
unsigned g_rumble_sent; u64 g_rumble_last_input;   // rumble diagnostics (the 5 s stats)
static unsigned long long g_ptr_until;   // shown until then (3 s after the stick or ZL was last used)
int g_ptr_view;                          // the pointer is up (port_menu_layout shows the bottom screen)
volatile int g_ptr_toggle;               // a right stick click asked to show or hide it (port_menu.c)
static int g_kind;                       // what the bottom screen showed last (bottom_kind)
static volatile int g_luigi_tap;         // a left stick click: touch the bottom screen's button at g_tap_x, g_tap_y
static int g_tap_x, g_tap_y;              // (the Mario/Luigi button on the map, a file's options button)

// An LCD framebuffer is 240 pixels per column, columns left to right, each column bottom to top.
static void convert_screen(int screen, u32* out, int flip) {
    MsrFramebuffer* f = &msr_fb[screen];
    u32 W = screen ? 320 : 400, H = 240, fmt = f->format & 7;
    if (!f->left) { memset(out, 0, W * H * 4); return; }
    u32 bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : 2;
    u32 stride = f->stride ? f->stride : 240 * bpp;
    const u8* base = g_mem + f->left;
    for (u32 x = 0; x < W; x++) {
        const u8* col = base + x * stride;
        for (u32 y = 0; y < H; y++) {
            const u8* p = col + (H - 1 - y) * bpp;
            u32 r, g, b;
            u16 h = (u16)(p[0] | (bpp > 1 ? p[1] << 8 : 0));
            switch (fmt) {
            case 0: r = p[3]; g = p[2]; b = p[1]; break;
            case 1: r = p[2]; g = p[1]; b = p[0]; break;
            case 3: r = ((h >> 11) & 31) << 3; g = ((h >> 5) & 63) << 2; b = (h & 31) << 3; break;
            case 2: r = ((h >> 11) & 31) << 3; g = ((h >> 6) & 31) << 3; b = ((h >> 1) & 31) << 3; break;
            default: r = (h >> 12) << 4; g = ((h >> 8) & 15) << 4; b = ((h >> 4) & 15) << 4; break;
            }
            // Rows go in bottom to top: the device uses OriginLowerLeft (the PICA's convention), so
            // deko3d tells the compositor to flip the whole window vertically (HAL_TRANSFORM_FLIP_V,
            // deko3d source/dk_swapchain.cpp). Our 2D-engine blits copy rows in memory order, so
            // the picture has to be stored upside down to come out the right way up.
            out[(flip ? H - 1 - y : y) * W + x] = r | (g << 8) | (b << 16) | 0xFF000000u;
        }
    }
}

void dkr_frame_end(void);
static int g_gpu_render;
static int g_debug;   // sdmc:/switch/msr/debug exists: a test run
static int g_shot_request, g_shots_left = 6;   // pictures of both screens when the pause view first comes up
static unsigned g_hires_shown, g_native_shown, g_interp_shown, g_interp_late;
static unsigned g_interp_held; static int g_interp_wait;

static unsigned g_distinct;   // different top-screen pictures shown (the frame counter)
static unsigned g_pace_n, g_pace_late;
static unsigned long long g_start_ns;
static int g_last_kind;
unsigned msr_frame_ms[4];
static double g_pace_sum, g_pace_sq;
// A picture of the whole Switch output (scaler, HUD and all) as tNNN_screen.png: with each automatic
// pair of pictures, and on both sticks pressed in together.
static int g_out_shot;
static volatile unsigned g_vsync_count;   // the display's refreshes (vsync_thread)
// each output picture's place among the display's refreshes: how many refreshes after the one before it
// (1 at 60 pictures a second: 0 or 2 is a picture shown for no or two refreshes), and how long after a refresh it was handed over
static unsigned g_step_hist[5], g_phase_n; static double g_phase_sum, g_phase_max, g_phase_min = 1e9;
#define BURST_ROWS 480u
static int g_burst_top = 120;   // the burst's first row from the top of the picture (burst.txt)
static unsigned long long g_ring_armed; static int g_ring_most;
static u8* g_ring; static unsigned g_ring_n; static int g_ring_pending; static unsigned short g_ring_grid[3][2400];
static u8* g_burst; static volatile int g_burst_go; static int g_burst_n, g_burst_on, g_burst_want, g_burst_files;
static char g_out_shot_tag[48];
static char g_run_dir[128];
static DkMemBlock g_out_mem;   // top-screen pictures shown from the scaler's picture, and not
// ---- automatic resolution (port menu: "Lower it when the GPU is busy") --------------------------
// Every half second: the share of time the GPU spent on the game's draws and VRAM work (dk_pica.c
// dkr_busy_ns; in-between frames included). Over 92%, or over 75% with 3 pictures shown late, it
// goes down half a step (3x, 2.5x, 2x, 1.5x); it goes back up when the next size up, priced by its
// pixels, would stay under 65%, and not sooner than 3 s after a change. A step up undone within
// 5 s doubles that wait (up to 60 s). Never above the menu's resolution. The change itself is
// taken between two frames (dk_pica.c dk_frame_boundary).
static unsigned g_late_total;   // pictures shown late since start
static u64 g_drs_ns[7];
static unsigned g_drs_changes;
// Load log: every scene change with its time, then each half second with file reads in it (the game
// threads' busy share, reads and their time), to see what a loading screen waits for.
static void load_watch(void) {
    extern volatile unsigned msr_scene_changes;
    extern volatile u64 msr_sched_idle_ns;
    extern unsigned long long msr_fs_read_ns, msr_fs_bytes;
    extern unsigned msr_fs_reads;
    static u64 start, t0, idle0, rns0, by0;
    static unsigned sc0, rd0;
    u64 now = msr_now_ns();
    if (!start) start = t0 = now;
    if (msr_scene_changes != sc0) { sc0 = msr_scene_changes; msr_receipt("load: scene change at %.2f s", (now - start) / 1e9); }
    if (now - t0 < 500000000ull) return;
    if (msr_fs_reads - rd0 >= 4) {
        double per = (now - t0) / 1e6, idle = (msr_sched_idle_ns - idle0) / 1e6;
        msr_receipt("load: %.1f s: game threads busy %.0f%%, %u reads, %.2f MB in %.0f ms", (now - start) / 1e9,
                    100.0 * (per - idle) / per, msr_fs_reads - rd0, (msr_fs_bytes - by0) / 1048576.0, (msr_fs_read_ns - rns0) / 1e6);
    }
    t0 = now; idle0 = msr_sched_idle_ns; rns0 = msr_fs_read_ns; by0 = msr_fs_bytes; rd0 = msr_fs_reads;
}

// The in-between pictures cost the game's core about a third of a heavy frame (they are drawn on
// it). When that core is full the game itself slows down, and its sound with it (World 1's castle,
// user 11-17): the in-between pictures are then left out until the load is well down again. The
// game keeps its speed; the picture is shown 30 times a second meanwhile.
static void interp_governor(void) {
    extern volatile u64 msr_sched_idle_ns;
    extern volatile int interp_on;
    static u64 t0, idle0, off_at;
    static int full, calm, held;
    u64 now = msr_now_ns();
    if (!g_set.fps60 || g_menu_open) { if (held && g_set.fps60) interp_on = 1; held = 0; t0 = 0; full = calm = 0; return; }
    if (!t0) { t0 = now; idle0 = msr_sched_idle_ns; return; }
    if (now - t0 < 500000000ull) return;
    double busy = 1.0 - (double)(msr_sched_idle_ns - idle0) / (double)(now - t0);
    t0 = now; idle0 = msr_sched_idle_ns;
    if (!held) {
        full = busy > 0.95 ? full + 1 : 0;
        if (full >= 2) { held = 1; interp_on = 0; off_at = now; calm = 0; full = 0; msr_receipt("60 fps: the game's core is full (%.0f%%): in-between pictures left out for now", busy * 100); }
    } else {
        calm = busy < 0.60 ? calm + 1 : 0;
        if (calm >= 4 && now - off_at > 3000000000ull) { held = 0; interp_on = 1; calm = 0; msr_receipt("60 fps: load down (%.0f%%): in-between pictures again", busy * 100); }
    }
}

static void drs_tick(void) {
    void dkr_drs_request(int halves);
    int dkr_scale_now(void);
    extern volatile u64 dkr_busy_ns;
    static u64 t0, b0, last_change, up_wait = 3000000000ull, last_up;
    static unsigned late0;
    static int cur, maxh_was, on_was = -1, over;
    // late pictures with the GPU under 75% busy came from elsewhere (shader compiles, loads): a lower
    // resolution did not help them (runs 107-141), so that rule needs 75% (was 65%)
    // up: the busy share expected at the next size must stay under k_up. That share was taken from
    // the pixel count (2.5x -> 3x: 1.44 times), far more than the GPU's time really grows (measured
    // 1.22: much of a draw's cost is not per pixel), so after a step down at a load the size never
    // came back while the GPU was over 45% busy. The growth is measured now at each change (r_est).
    static float k_down = 0.92f, k_late = 0.75f, k_up = 0.85f;   // (down was 0.80 before the draws went to the GPU as they come)
    static double r_est = 1.25, busy_before;
    static int changed_dir, since_change;
    static int read_test;
    if (!read_test) {   // sdmc:/switch/sm3dl/drs_test "down late up" thresholds, for testing the switching
        read_test = 1;
        FILE* f = fopen(DIR "/drs_test", "r");
        if (f) {
            if (fscanf(f, "%f %f %f", &k_down, &k_late, &k_up) == 3)
                msr_receipt("auto resolution: test thresholds down %.2f, late %.2f, up %.2f", k_down, k_late, k_up);
            fclose(f);
        }
    }
    int maxh = port_menu_scale_halves();
    u64 now = msr_now_ns();
    static u64 tick_prev;   // time at each size, for the report
    if (tick_prev && now > tick_prev) { int h = dkr_scale_now(); if (h >= 0 && h < 7) g_drs_ns[h] += now - tick_prev; }
    tick_prev = now;
    if (maxh != maxh_was || g_set.drs != on_was) {   // the menu changed: start over from the chosen size
        if (on_was == 1 && cur != maxh) dkr_drs_request(maxh);
        maxh_was = maxh; on_was = g_set.drs; cur = maxh; over = 0;
        t0 = 0;
    }
    if (!g_set.drs || maxh <= 3 || g_menu_open) { t0 = 0; return; }
    if (!t0) { t0 = now; b0 = dkr_busy_ns; late0 = g_late_total; return; }
    if (now - t0 < 500000000ull) return;
    double busy = (double)(dkr_busy_ns - b0) / (double)(now - t0);
    unsigned late = g_late_total - late0;
    t0 = now; b0 = dkr_busy_ns; late0 = g_late_total;
    if (changed_dir && ++since_change == 2) {   // the second half second at the new size: how the GPU's time changed with it
        double r = changed_dir > 0 ? busy / busy_before : busy_before / busy;
        if (busy > 0.1 && busy_before > 0.1 && r > 0.8 && r < 2.5) {
            if (r < 1.02) r = 1.02;
            if (r > 1.8) r = 1.8;
            r_est = 0.5 * r_est + 0.5 * r;
        }
        changed_dir = 0;
    }
    int want = cur;
    if (busy > k_down || (busy > k_late && late >= 3)) {
        if (++over >= 1 && cur > 3) want = cur - 1;
    } else {
        over = 0;
        if (cur < maxh && now - last_change > up_wait && busy * r_est < k_up) want = cur + 1;
    }
    if (want == cur) return;
    if (want < cur && last_up && now - last_up < 5000000000ull) {   // a step up that did not hold
        up_wait = up_wait * 2 > 60000000000ull ? 60000000000ull : up_wait * 2;
    } else if (want < cur) up_wait = up_wait > 3000000000ull ? up_wait - 1000000000ull : 3000000000ull;
    if (want > cur) last_up = now; else last_up = 0;
    msr_receipt("auto resolution: %d.%dx -> %d.%dx (GPU busy %.0f%%, %u late; a size up is taken to cost %.2f times)", cur / 2, cur & 1 ? 5 : 0, want / 2, want & 1 ? 5 : 0,
                busy * 100, late, r_est);
    changed_dir = want > cur ? 1 : -1; since_change = 0; busy_before = busy;
    cur = want;
    last_change = now;
    g_drs_changes++;
    dkr_drs_request(cur);
}

// The port menu's pieces, drawn blended over the output (hud_fsh.glsl): ui_begin once, then each
// piece: image descriptor (-1: none), its place in output pixels from the top left, mode, opacity.
static void ui_begin(void) {
    DkGpuAddr hd = dkMemBlockGetGpuAddr(g_hud_data);
    DkViewport vp = {0, 0, FB_W, FB_H, 0.0f, 1.0f};
    dkCmdBufSetViewports(g_cmd, 0, &vp, 1);
    DkScissor sc = {0, 0, FB_W, FB_H};
    dkCmdBufSetScissors(g_cmd, 0, &sc, 1);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(g_cmd, &rs);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkColorStateSetBlendEnable(&cs, 0, true);
    dkCmdBufBindColorState(g_cmd, &cs);
    DkBlendState bls;
    dkBlendStateDefaults(&bls);
    dkBlendStateSetFactors(&bls, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_Zero, DkBlendFactor_One);
    dkCmdBufBindBlendStates(g_cmd, 0, &bls, 1);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(g_cmd, &cw);
    DkDepthStencilState dss;
    dkDepthStencilStateDefaults(&dss);
    dss.depthTestEnable = false;
    dss.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(g_cmd, &dss);
    dkCmdBufBindImageDescriptorSet(g_cmd, hd + 0x100, 8);
    dkCmdBufBindSamplerDescriptorSet(g_cmd, hd + 0x200, 2);
    DkShader const* hs[2] = {&g_hud_vsh, &g_hud_fsh};
    dkCmdBufBindShaders(g_cmd, DkStageFlag_GraphicsMask, hs, 2);
    dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);   // the uploads into the images are done
}
static void ui_region(int img, float dx, float dy, float dw, float dh,
                      float sx, float sy, float sw, float sh, float mode, float op) {
    DkGpuAddr hd = dkMemBlockGetGpuAddr(g_hud_data);
    DkResHandle th = dkMakeTextureHandle(img < 0 ? 0 : img, 0);
    dkCmdBufBindTextures(g_cmd, DkStage_Fragment, 0, &th, 1);
    float u[12] = {dx, (float)FB_H - dy - dh, dw, dh, sx, sy, sw, sh, mode, op, 0, 0};
    dkCmdBufPushConstants(g_cmd, hd, 48, 0, 48, u);
    DkBufExtents ub = {hd, 48};
    dkCmdBufBindUniformBuffers(g_cmd, DkStage_Vertex, 0, &ub, 1);
    dkCmdBufBindUniformBuffers(g_cmd, DkStage_Fragment, 0, &ub, 1);
    dkCmdBufDraw(g_cmd, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
}

static void ui_piece(int img, float dx, float dy, float dw, float dh, float mode, float op) {
    ui_region(img, dx, dy, dw, dh, 0, 0, 320, 240, mode, op);
}

static void draw_coop_hud(const Rect* top) {
    CoopHudSprite sprites[COOP_HUD_SLOTS];
    msr_coop_hud_snapshot(sprites);
    if (!sprites[0].opacity && !sprites[1].opacity) return;
    static int uploaded;
    if (!uploaded) {
        // Upload the four pieces once. The staging area is beyond both LCD images.
        u8* pixels = (u8*)g_upload + COOP_ATLAS_UPLOAD;
        memset(pixels, 0, COOP_ATLAS_W * COOP_ATLAS_H * 4);
        for (int icon = 0; icon < COOP_HUD_ART_COUNT; icon++) {
            int w, h;
            const u8* art = msr_coop_hud_art(icon, &w, &h);
            int x = (icon & 1) * (COOP_ATLAS_W / 2), y = (icon >> 1) * (COOP_ATLAS_H / 2);
            for (int row = 0; row < h; row++)
                memcpy(pixels + 4 * ((y + row) * COOP_ATLAS_W + x), art + 4 * (h - 1 - row) * w, 4 * w);
        }
        DkImageView view;
        dkImageViewDefaults(&view, &g_coop_atlas);
        DkCopyBuf src = {dkMemBlockGetGpuAddr(g_up_mem) + COOP_ATLAS_UPLOAD, 0, 0};
        DkImageRect dst = {0, 0, 0, COOP_ATLAS_W, COOP_ATLAS_H, 1};
        dkCmdBufCopyBufferToImage(g_cmd, &src, &view, &dst, 0);
        uploaded = 1;
    }
    ui_begin();
    dkCmdBufBindImageDescriptorSet(g_cmd, dkMemBlockGetGpuAddr(g_hud_data) + 0x260, 1);
    float scale_x = top->w / 400.0f, scale_y = top->h / 240.0f;
    for (int i = 0; i < COOP_HUD_SLOTS; i++) {
        const CoopHudSprite* s = &sprites[i];
        if (!s->opacity) continue;
        int w, h;
        msr_coop_hud_art(s->icon, &w, &h);
        ui_region(0, top->x + s->x * scale_x, top->y + s->y * scale_y,
                  w * scale_x, h * scale_y, (s->icon & 1) * 160.0f, (s->icon >> 1) * 120.0f,
                  w * (320.0f / COOP_ATLAS_W), h * (240.0f / COOP_ATLAS_H), 5, s->opacity / 255.0f);
    }
    dkCmdBufBarrier(g_cmd, DkBarrier_Fragments, 0);
}

// Smooth edges: the top picture (img, w x h) drawn into the output rectangle with FXAA
// (aa_fsh.glsl) instead of copied. dr: the rectangle in output pixels, row 0 at the bottom.
static void aa_draw(const DkImage* img, const DkImageRect* dr, int slot) {
    DkGpuAddr hd = dkMemBlockGetGpuAddr(g_hud_data);
    u8* d = (u8*)dkMemBlockGetCpuAddr(g_hud_data);
    DkImageView iv;
    dkImageViewDefaults(&iv, img);
    dkImageDescriptorInitialize((DkImageDescriptor*)(d + 0x140 + 0x20 * slot), &iv, false, false);
    DkViewport vp = {0, 0, FB_W, FB_H, 0.0f, 1.0f};
    dkCmdBufSetViewports(g_cmd, 0, &vp, 1);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(g_cmd, &rs);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkCmdBufBindColorState(g_cmd, &cs);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(g_cmd, &cw);
    DkDepthStencilState dss;
    dkDepthStencilStateDefaults(&dss);
    dss.depthTestEnable = false;
    dss.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(g_cmd, &dss);
    dkCmdBufBindImageDescriptorSet(g_cmd, hd + 0x100, 8);
    dkCmdBufBindSamplerDescriptorSet(g_cmd, hd + 0x200, 2);
    DkResHandle th = dkMakeTextureHandle(2 + slot, 1);
    dkCmdBufBindTextures(g_cmd, DkStage_Fragment, 0, &th, 1);
    DkShader const* hs[2] = {&g_hud_vsh, &g_aa_fsh};
    dkCmdBufBindShaders(g_cmd, DkStageFlag_GraphicsMask, hs, 2);
    dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    float u[12] = {(float)dr->x, (float)dr->y, (float)dr->width, (float)dr->height, 0, 0, 320, 240, 0, 1, 0, 0};
    dkCmdBufPushConstants(g_cmd, hd, 48, 0, 48, u);
    DkBufExtents ub = {hd, 48};
    dkCmdBufBindUniformBuffers(g_cmd, DkStage_Vertex, 0, &ub, 1);
    dkCmdBufBindUniformBuffers(g_cmd, DkStage_Fragment, 0, &ub, 1);
    dkCmdBufDraw(g_cmd, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
    dkCmdBufBarrier(g_cmd, DkBarrier_Fragments, 0);
}

// The bottom screen's large picture (dk_pica.c dkr_hires_bottom), or the last one for up to 0.2 s:
// switching to the native picture for a frame and back, as a transfer redid it, shook the picture.
static int bottom_hires(u32 addr, DkImage** img, u32* w, u32* h) {
    static DkImage* last;
    static u32 lw, lh;
    static u64 at;
    int dkr_hires_bottom(u32 addr, DkImage** img, u32* w, u32* h);
    u64 now = msr_now_ns();
    // a change of size sets the large pictures up again: the last one is then a picture of the old
    // size read at the new one (one picture of scrambled pieces at the goal pole, user 11-17)
    extern volatile unsigned dkr_hires_gen;
    static unsigned gen;
    if (gen != dkr_hires_gen) { gen = dkr_hires_gen; last = 0; }
    if (g_gpu_render && dkr_hires_bottom(addr, img, w, h)) { last = *img; lw = *w; lh = *h; at = now; return 1; }
    if (last && now - at < 200000000ull) { *img = last; *w = lw; *h = lh; return 1; }
    return 0;
}

static void present(void) {
    if (g_gpu_render) dkr_frame_end();
    load_watch();
    { extern volatile int dkr_smooth_tex; dkr_smooth_tex = g_set.smooth_tex; }
    { extern volatile int dkr_wide; extern float msr_wide_cull_k; dkr_wide = g_set.wide && g_set.layout == LAYOUT_TOP_ONLY; msr_wide_cull_k = dkr_wide ? 16.f / 15.f : 1.f; }   // widescreen: the world camera 16/15 wider (os/hle_hid_gsp.c), other top draws squeezed (dk_pica.c)
    if (g_gpu_render) drs_tick();
    if (g_gpu_render) interp_governor();
    port_menu_cheats_apply();   // the cheats, once per refresh
    // only convert the screens when the game showed a new picture on one of them; the menu (open,
    // or just closed) and a layout change redraw the output from the last pictures
    static unsigned seen[2] = {~0u, ~0u};
    static int last_layout = -1, menu_was_open;
    static u32 last_picker;
    u32 picker = msr_player_picker_frame();
    int fresh = picker != last_picker || msr_fb[0].swaps != seen[0] || msr_fb[1].swaps != seen[1];
    int redraw = g_menu_open || menu_was_open || last_layout != g_set.layout;
    {   // the new top picture's in-between picture is still on its way (drawn on its own thread): the
        // new picture waits a refresh, so the in-between one is shown first, as when it was drawn at once
        int interp_waiting_for(u32 fb);
        static int held;
        if (fresh && !redraw && g_gpu_render && g_set.fps60 && msr_fb[0].swaps != seen[0] && interp_waiting_for(msr_fb[0].left) && held < 2) { held++; g_interp_held++; return; }
        held = 0;
    }
    if (!fresh && !redraw) return;
    menu_was_open = g_menu_open;
    last_layout = g_set.layout;
    last_picker = picker;
    unsigned seen_top_swaps = seen[0];
    seen[0] = msr_fb[0].swaps; seen[1] = msr_fb[1].swaps;
    MSR_PERF_BEGIN(PERF_PRESENT);
    // the GPU renderer converts the screens on the GPU from its copy of VRAM; otherwise (or for a
    // framebuffer outside VRAM) the CPU does it
    DkGpuAddr up = dkMemBlockGetGpuAddr(g_up_mem);
    int done0 = 0, done1 = 0;
    // 60 pictures a second (port menu, gpu/interp.c): a new top-screen picture is first shown as the
    // in-between picture leading into it, for one refresh, then itself. SM3DL draws its next frame
    // right after a new picture is latched, so the GPU has a whole frame for both.
    u32 top_addr = msr_fb[0].left, bot_addr = msr_fb[1].left;
    int back = 0;
    g_last_kind = 0;
    {   // how long each of the game's frames took (top-screen swap to swap), the last four
        static unsigned sw; static unsigned long long at; extern unsigned msr_frame_ms[4];
        if (msr_fb[0].swaps != sw) { unsigned long long t = msr_now_ns(); if (at) { msr_frame_ms[3] = msr_frame_ms[2]; msr_frame_ms[2] = msr_frame_ms[1]; msr_frame_ms[1] = msr_frame_ms[0]; msr_frame_ms[0] = (unsigned)((t - at) / 1000000ull); } at = t; sw = msr_fb[0].swaps; }
    }
    if (fresh && msr_fb[0].swaps != seen_top_swaps && g_gpu_render && g_set.fps60) {
        static u32 cur_left;
        int is_new = msr_fb[0].left != cur_left;
        cur_left = msr_fb[0].left;
        u32 dkr_interp_take(u32 addr, int* ready);
        int ready;
        if (!is_new) { extern volatile int interp_on; static unsigned nl2; if (interp_on > 0 && nl2 < 20) { nl2++; msr_receipt("top swap %u to the same picture %08X at %.2f s", msr_fb[0].swaps, cur_left, (msr_now_ns() - g_start_ns) / 1e9); } }
        if (is_new) {
            u32 ia = dkr_interp_take(cur_left, &ready);
            if (ia) { top_addr = ia; g_interp_shown++; if (!ready) g_interp_late++; g_interp_wait = 1; }
            else {   // why not: for the hunt of in-between pictures made and not shown
                extern volatile int interp_on; static unsigned nl;
                if (interp_on > 0 && nl < 40) { nl++; u32 sq, sn, fo; void dkr_interp_state(u32*, u32*, u32*); dkr_interp_state(&sq, &sn, &fo); int interp_waiting_for(u32); int interp_busy(void);
                    msr_receipt("no in-between picture for %08X at %.2f s: made %u, taken %u, the last one was for %08X; waiting %d, thread busy %d; top swaps %u (before %u)", cur_left, (msr_now_ns() - g_start_ns) / 1e9, sq, sn, fo, interp_waiting_for(cur_left), interp_busy(), msr_fb[0].swaps, seen_top_swaps); }
            }
            g_last_kind = ia ? 1 : 2;   // 1 an in-between picture is shown now, 2 a new frame with none
        }
    }
    if (fresh) {   // a different top-screen picture than the last one shown: the frame counter and pacing
        static u32 last_top;
        static unsigned long long prev;
        if (top_addr != last_top) {
            unsigned long long now = msr_now_ns();
            g_distinct++;
            if (prev) {
                double ms = (now - prev) / 1e6;
                g_pace_n++; g_pace_sum += ms; g_pace_sq += ms * ms;
                if (ms > (g_set.fps60 ? 22.0 : 38.0)) {
                    g_pace_late++; g_late_total++;
                    // each late picture, for the stutter hunt: what was shown late, and the game's last frame times
                    static unsigned nl;
                    if (nl < 150) { nl++; extern unsigned msr_frame_ms[4];
                        msr_receipt("late: %.1f ms since the last picture, at %.1f s: %s; the game's last frames took %u %u %u %u ms", ms, (now - g_start_ns) / 1e9,
                                    g_last_kind == 1 ? "an in-between picture" : g_last_kind == 2 ? "a frame without its in-between picture" : "a frame after its in-between picture",
                                    msr_frame_ms[0], msr_frame_ms[1], msr_frame_ms[2], msr_frame_ms[3]); }
                }
            }
            prev = now;
            last_top = top_addr;
        }
    }
    if (fresh && g_gpu_render) {
        int dkr_record_screen(DkCmdBuf cmd, int screen, u32 addr, u32 stride, u32 format, DkGpuAddr out, u32 out_word);
        done0 = dkr_record_screen(g_cmd, 0, top_addr, msr_fb[0].stride, msr_fb[0].format, up, 0);
        if (!picker) done1 = dkr_record_screen(g_cmd, 1, bot_addr, msr_fb[1].stride, msr_fb[1].format, up, 400 * 240);
    }
    if (fresh && !done0) convert_screen(0, g_upload, 1);
    if (fresh && picker) msr_player_picker_draw(g_upload + 400 * 240, picker, 1);
    else if (fresh && !done1) convert_screen(1, g_upload + 400 * 240, 1);
    mutexLock(&g_qlock);
    int slot = dkQueueAcquireImage(g_pqueue, g_swap);
    mutexUnlock(&g_qlock);
    DkImageView fbv, sv[2];
    dkImageViewDefaults(&fbv, &g_fb[slot]);
    dkCmdBufBindRenderTarget(g_cmd, &fbv, NULL);
    // the whole output: the scissor is GPU state the game's draws leave behind (test 11's clear
    // missed the corners, and the closed menu stayed there)
    DkScissor fsc = {0, 0, FB_W, FB_H};
    dkCmdBufSetScissors(g_cmd, 0, &fsc, 1);
    dkCmdBufClearColorFloat(g_cmd, 0, DkColorMask_RGBA, 0, 0, 0, 1);
    for (int k = 0; k < 2; k++) {
        dkImageViewDefaults(&sv[k], &g_scr[k]);
        if (!fresh) continue;   // the images still hold the last pictures
        u32 W = k ? 320 : 400;
        DkCopyBuf src = {up + (k ? 400 * 240 * 4 : 0), 0, 0};
        DkImageRect r = {0, 0, 0, W, 240, 1};
        dkCmdBufCopyBufferToImage(g_cmd, &src, &sv[k], &r, 0);
    }
    // single-screen mode: the file select screen and the dialogs come up by themselves and go away
    // when the game moves on; the pause menu likewise. A few pictures in a row decide, so transitions
    // do not flicker.
    if (fresh) {
        g_kind = picker ? BK_DIALOG : g_set.layout == LAYOUT_TOP_ONLY ? bottom_kind() : BK_NONE;
        static int on_count, off_count;
        {   // after a scene change the first new bottom-screen picture decides: the file select or a
            // dialog ends at once if it is gone (instead of after 10 pictures); switching away at the
            // scene change itself flickered at the title screen, which changes scene several times
            extern volatile unsigned msr_scene_changes;
            static unsigned sc_seen;
            if (msr_scene_changes != sc_seen) {
                sc_seen = msr_scene_changes;
                if (g_auto_bottom && g_kind != BK_FILES && g_kind != BK_DIALOG && g_kind != BK_INFO) {
                    g_auto_bottom = 0; on_count = 0;
                    msr_receipt("single screen: scene change, file select or dialog gone, back to the top screen");
                }
            }
        }
        if (g_kind == BK_FILES || g_kind == BK_DIALOG || g_kind == BK_INFO) { off_count = 0; if (++on_count >= 3 && !g_auto_bottom) { g_auto_bottom = 1; msr_receipt("single screen: %s up, showing the bottom screen (rule %d; %06X %06X %06X %06X %06X %06X)", g_kind == BK_FILES ? "file select" : g_kind == BK_INFO ? "a file's screen" : "a dialog", g_kind == BK_FILES ? g_files_rule : 0,
                                                                                bpx(4, 4) & 0xFFFFFF, bpx(160, 60) & 0xFFFFFF, bpx(300, 60) & 0xFFFFFF, bpx(160, 124) & 0xFFFFFF, bpx(160, 188) & 0xFFFFFF, bpx(300, 232) & 0xFFFFFF); } }
        else { on_count = 0; if (++off_count >= 30 && g_auto_bottom) { g_auto_bottom = 0; msr_receipt("single screen: file select or dialog gone, back to the top screen"); } }   // (30: the fades between a file's screen and its question took over 10, run466; a scene change still ends it at once)
        static int p_on, p_off;
        if (g_kind == BK_PAUSE) {
            p_off = 0;
            if (++p_on >= 2 && !g_map_view) { g_map_view = 1; msr_receipt("single screen: pause menu up, showing the bottom screen"); if (g_debug && g_shots_left > 0) { g_shots_left--; g_shot_request = 1; } }
        } else {
            p_on = 0;
            if (++p_off >= 3 && g_map_view) { g_map_view = 0; msr_receipt("single screen: pause menu gone, back to the top screen"); }
        }
    }
    g_ptr_view = !picker && g_set.layout == LAYOUT_TOP_ONLY && msr_now_ns() < g_ptr_until;
    // the screens where the port menu's layout puts them
    Rect tr, br;
    port_menu_layout(&tr, &br);
    // single-screen mode: the bottom screen (file select, dialogs, pause menu, the pointer's view)
    // fades in over the top screen's picture, which stays behind it, dimmed, in place of black bars
    // at its sides, and fades out again (it used to cut in and out)
    static float bfade;
    Rect br0 = br;
    {
        static u64 bf_t;
        u64 bnow = msr_now_ns();
        float dt = bf_t ? (float)(bnow - bf_t) * 1e-9f : 0.f;
        bf_t = bnow;
        if (dt > 0.1f) dt = 0.1f;
        if (picker || g_set.layout != LAYOUT_TOP_ONLY) bfade = 0;
        else {
            bfade += (br.w ? dt : -dt) / 0.2f;
            if (bfade > 1) bfade = 1;
            if (bfade < 0) bfade = 0;
            tr = g_set.wide ? (Rect){0, 0, 1280, 720} : (Rect){40, 0, 1200, 720};
            br = (Rect){0, 0, 0, 0};   // drawn as a piece below
        }
    }
    // (the output image is shown upside down under OriginLowerLeft: its row 0 is the bottom of the TV)
    DkImageRect ts = {0, 0, 0, 400, 240, 1}, td = {(u32)tr.x, (u32)(FB_H - tr.y - tr.h), 0, (u32)tr.w, (u32)tr.h, 1};
    DkImageRect bs = {0, 0, 0, 320, 240, 1}, bd = {(u32)br.x, (u32)(FB_H - br.y - br.h), 0, (u32)br.w, (u32)br.h, 1};
    // the resolution scaler: the top screen from the large picture made from the game's render
    // target (dk_pica.c k_hires), while its framebuffer still holds what that picture was made for
    DkImage* hi = 0;
    u32 hw = 0, hh = 0;
    if (tr.w && g_gpu_render) {
        int dkr_hires_top(u32 addr, DkImage** img, u32* w, u32* h);
        static DkImage* last_hi;
        static u32 last_hw, last_hh;
        static u64 last_at;
        u64 tnow = msr_now_ns();
        extern volatile unsigned dkr_hires_gen;
        static unsigned hgen;
        if (hgen != dkr_hires_gen) { hgen = dkr_hires_gen; last_hi = 0; }
        if (dkr_hires_top(top_addr, &hi, &hw, &hh)) { g_hires_shown++; last_hi = hi; last_hw = hw; last_hh = hh; last_at = tnow; }
        else if (last_hi && tnow - last_at < 100000000ull) { hi = last_hi; hw = last_hw; hh = last_hh; g_hires_shown++; }   // the last large one: a native picture between large ones shook
        else g_native_shown++;
    }
    if (tr.w && hi) {
        DkImageView hv;
        dkImageViewDefaults(&hv, hi);
        DkImageRect hs = {0, 0, 0, hw, hh, 1};
        dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image);   // the renderer's kernel wrote it
        if (g_set.aa) aa_draw(hi, &td, slot);
        else dkCmdBufBlitImage(g_cmd, &hv, &hs, &fbv, &td, DkBlitFlag_FilterLinear, 0);
    } else if (tr.w) {
        if (g_set.aa) { dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image); aa_draw(&g_scr[0], &td, slot); }
        else dkCmdBufBlitImage(g_cmd, &sv[0], &ts, &fbv, &td, DkBlitFlag_FilterLinear, 0);
    }
    if (br.w) {   // the bottom screen: its large picture when the scaler made one (sharper menus)
        DkImage* hb = 0;
        u32 hbw = 0, hbh = 0;
        if (!picker && bottom_hires(bot_addr, &hb, &hbw, &hbh)) {
            DkImageView hbv;
            dkImageViewDefaults(&hbv, hb);
            DkImageRect hbs = {0, 0, 0, hbw, hbh, 1};
            dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image);
            dkCmdBufBlitImage(g_cmd, &hbv, &hbs, &fbv, &bd, DkBlitFlag_FilterLinear, 0);
        } else dkCmdBufBlitImage(g_cmd, &sv[1], &bs, &fbv, &bd, DkBlitFlag_FilterLinear, 0);
    }
    if (tr.w && !picker && !g_map_view && !g_auto_bottom && !g_ptr_view)
        draw_coop_hud(&tr);
    int hud = !picker && g_set.layout == LAYOUT_TOP_ONLY && g_set.hud && !g_map_view && !g_auto_bottom && !g_ptr_view && g_kind == BK_HUD;   // the corner HUD (port menu)
    if (hud || bfade > 0) {
        // single-screen mode: the course HUD's pieces of the bottom screen over the top one: the bar
        // (course name, star medals, lives) at 1.5x in the middle of the top edge, between the top
        // screen's coins and timer, and the item box (its ring, cut round) under the timer. And the
        // pointer, over the bottom screen when that is shown for it.
        // {sx, sy, w, h} bottom-screen rows from the top; {dx, dy, dw, dh} output pixels from the top left; mode
        struct Piece { float sx, sy, w, h, dx, dy, dw, dh, mode, op; };
        struct Piece pc[6];
        int np = 0;
        if (bfade > 0) {
            pc[np++] = (struct Piece){0, 0, 1, 1, 0, 0, FB_W, FB_H, 4, 0.6f * bfade};          // the top picture dimmed
            pc[np++] = (struct Piece){0, 0, 320, 240, 160, 0, 960, 720, 1, bfade};            // the bottom screen
        }
        if (hud) {
            pc[np++] = (struct Piece){0, 0, 320, 35, 400, 6, 480, 52.5f, 1, 1};
            { extern volatile int dkr_wide, dkr_wide_corners; pc[np++] = (struct Piece){86, 54, 148, 148, (dkr_wide && dkr_wide_corners ? 1280 : 1240) - 10 - 118, 86, 118, 118, 2, 1}; }   // under the timer, which is 40 px further out with the corner HUD at the edges
        }
        if (g_ptr_view && br0.w) {
            float px = br0.x + g_ptr_x * br0.w / 320.0f, py = br0.y + g_ptr_y * br0.h / 240.0f;
            pc[np++] = (struct Piece){0, 0, 1, 1, px - 30, py - 30, 60, 60, 3, 1};
        }
        // Drawn (not blitted) so the dark backgrounds can be see-through: hud_fsh.glsl.
        DkGpuAddr hd = dkMemBlockGetGpuAddr(g_hud_data);
        DkViewport vp = {0, 0, FB_W, FB_H, 0.0f, 1.0f};
        dkCmdBufSetViewports(g_cmd, 0, &vp, 1);
        DkRasterizerState rs;
        dkRasterizerStateDefaults(&rs);
        rs.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(g_cmd, &rs);
        DkColorState cs;
        dkColorStateDefaults(&cs);
        dkColorStateSetBlendEnable(&cs, 0, true);
        dkCmdBufBindColorState(g_cmd, &cs);
        DkBlendState bls;
        dkBlendStateDefaults(&bls);
        dkBlendStateSetFactors(&bls, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_Zero, DkBlendFactor_One);
        dkCmdBufBindBlendStates(g_cmd, 0, &bls, 1);
        DkColorWriteState cw;
        dkColorWriteStateDefaults(&cw);
        dkCmdBufBindColorWriteState(g_cmd, &cw);
        DkDepthStencilState dss;
        dkDepthStencilStateDefaults(&dss);
        dss.depthTestEnable = false;
        dss.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(g_cmd, &dss);
        // the bottom screen's pieces from its large picture when there is one (linear filtering: no
        // shimmer when they animate), else from the native one
        int hud_img = 0, hud_smp = 0;
        {
            DkImage* hb = 0;
            u32 hbw = 0, hbh = 0;
            if (!picker && bottom_hires(bot_addr, &hb, &hbw, &hbh)) {
                DkImageView hv;
                dkImageViewDefaults(&hv, hb);
                dkImageDescriptorInitialize((DkImageDescriptor*)((u8*)dkMemBlockGetCpuAddr(g_hud_data) + 0x1A0 + 0x20 * slot), &hv, false, false);
                hud_img = 5 + slot; hud_smp = 1;
            }
        }
        dkCmdBufBindImageDescriptorSet(g_cmd, hd + 0x100, 8);
        dkCmdBufBindSamplerDescriptorSet(g_cmd, hd + 0x200, 2);
        DkResHandle th = dkMakeTextureHandle(hud_img, hud_smp);
        dkCmdBufBindTextures(g_cmd, DkStage_Fragment, 0, &th, 1);
        DkShader const* hs[2] = {&g_hud_vsh, &g_hud_fsh};
        dkCmdBufBindShaders(g_cmd, DkStageFlag_GraphicsMask, hs, 2);
        dkCmdBufBarrier(g_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);   // the blits and uploads into the images are done
        for (int k = 0; k < np; k++) {
            struct Piece* q = &pc[k];
            float u[12] = {q->dx, (float)FB_H - q->dy - q->dh, q->dw, q->dh,
                           q->sx, 240.0f - q->sy - q->h, q->w, q->h, q->mode, q->op, 0, 0};
            dkCmdBufPushConstants(g_cmd, hd, 48, 0, 48, u);
            DkBufExtents ub = {hd, 48};
            dkCmdBufBindUniformBuffers(g_cmd, DkStage_Vertex, 0, &ub, 1);
            dkCmdBufBindUniformBuffers(g_cmd, DkStage_Fragment, 0, &ub, 1);
            dkCmdBufDraw(g_cmd, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
        }
        dkCmdBufBarrier(g_cmd, DkBarrier_Fragments, 0);   // before the blits that follow
    }
    {   // burst.txt "T N" in the game folder: N consecutive output pictures (24 at most), rows 120 to 599 (a fifth
        // number: the first row, 0 to 240), as
        // burst.raw in the run folder: from T seconds after the start, or, with T below 0, each time the
        // right stick is pressed in alone (burst.raw, burst1.raw, ... four a run). For looking at what
        // the display is given picture by picture (flicker, shimmer), which the console's 30 fps video hides.
        static int bst = -1; static float bt; static int bn; static int bl; static int bo;
        extern volatile int interp_wrap_event; extern int interp_off;
        extern int interp_drawlog; void interp_drawlog_open(const char* path); void interp_drawlog_note(const char* what, int n);
        if (bst < 0) { bst = 0; FILE* f = fopen(DIR "/burst.txt", "r"); if (f) { int by = 120; if (fscanf(f, "%f %d %d %d %d", &bt, &bn, &bl, &bo, &by) >= 2 && bn > 0) { g_burst_top = by < 0 ? 0 : by > 240 ? 240 : by;  if (bo) interp_off = bo; if (bl) { char p[300]; snprintf(p, sizeof p, "%s/interp_draws.txt", g_run_dir); interp_drawlog_open(p); } if (bn > 24) bn = 24; bst = 1; { extern int interp_stats; interp_stats = 1; } } fclose(f); } }
        // (third number 2 or 3: a burst each time a texture shift starts over in an unusual way; fourth: test switches, MSR_INTERP_OFF's sum)
        if (bst == 1 && (bl & 2) && interp_wrap_event) { interp_wrap_event = 0; if (!g_burst_n && !g_burst_want && (msr_now_ns() - g_start_ns) / 1e9 >= 45) { g_burst_go = 1; msr_receipt("test: a texture shift started over: burst"); } }
        // third number 4: the flash catcher. Every output picture goes into a ring of 24; a picture
        // that stands apart from both its neighbours over an area (see ring_flash) is saved with the 11
        // before and the 12 after it, and the draws of the last in-between pictures with them. The
        // right stick saves the ring as it is.
        if (bst == 1 && (bl & 4)) {
            if (!g_ring) { g_ring = malloc((size_t)24 * BURST_ROWS * FB_W * 4); if (g_ring) interp_drawlog = 2; }
            if (g_ring && !g_out_shot && g_burst_files < 8) { g_out_shot = 1; g_burst_on = 2; }
            // (11-21: it went off on anything that moved, the camera most of all. Now the right stick
            // arms it for 20 seconds: the user stands still and looks at the thing that flashes.)
            if (g_burst_go) { g_burst_go = 0; if (msr_now_ns() > g_ring_armed) { g_ring_armed = msr_now_ns() + 20000000000ull; g_ring_most = 0; msr_receipt("test: flash catcher armed for 20 s at %.1f s", (msr_now_ns() - g_start_ns) / 1e9); } }
            if (g_ring_armed && msr_now_ns() > g_ring_armed && !g_ring_pending) { g_ring_armed = 0; msr_receipt("test: flash catcher's 20 s over; the most cells that stood apart in a picture not kept: %d", g_ring_most); }
        } else
        if (bst == 1 && !g_burst_want && g_burst_files < 4 && !g_out_shot && (bt < 0 ? g_burst_go : (msr_now_ns() - g_start_ns) / 1e9 >= bt)) {
            if (!g_burst) g_burst = malloc((size_t)bn * BURST_ROWS * FB_W * 4);
            if (g_burst && g_burst_n < bn) { g_out_shot = 1; g_burst_on = 1; if (bl) { interp_drawlog = 1; interp_drawlog_note("burst picture asked", g_burst_n); } }
            else if (bl && interp_drawlog) { interp_drawlog = 0; interp_drawlog_note("burst end", bn); }
            else { g_burst_want = g_burst ? bn : 0; g_burst_go = 0; if (bt >= 0 || !g_burst) bst = 2; }
        }
    }
    if (g_out_shot == 1) {   // the output into memory the CPU reads after the wait below, before the frame counter and the port menu go on it
        if (!g_out_mem) {
            DkMemBlockMaker mm;
            dkMemBlockMakerDefaults(&mm, g_dev, (FB_W * FB_H * 4 + 0xFFF) & ~0xFFFu);
            mm.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
            g_out_mem = dkMemBlockCreate(&mm);
        }
        dkCmdBufBarrier(g_cmd, DkBarrier_Full, 0);
        DkCopyBuf ob = {dkMemBlockGetGpuAddr(g_out_mem), 0, 0};
        DkImageRect orr = {0, 0, 0, FB_W, FB_H, 1};
        dkCmdBufCopyImageToBuffer(g_cmd, &fbv, &orr, &ob, 0);
        g_out_shot = 2;
    }
    if (g_set.show_fps) {   // pictures the game showed on the top screen in the last half second or so
        static unsigned long long t0;
        static unsigned s0;
        static int fps10;
        unsigned long long t = msr_now_ns();
        // different pictures shown: the game's own (SM3DL shows each twice) and in-between ones
        if (!t0) { t0 = t; s0 = g_distinct; }
        if (t - t0 >= 500000000ull) {
            fps10 = (int)((g_distinct - s0) * 10000000000ull / (t - t0));
            if (fps10 > 999) fps10 = 999;
            t0 = t;
            s0 = g_distinct;
        }
        DkImageView fv;
        dkImageViewDefaults(&fv, &g_fps_img);
        const u32* px = port_menu_fps(fps10);
        if (px) {
            u32* dst = (u32*)dkMemBlockGetCpuAddr(g_fps_mem);
            for (u32 y = 0; y < FPS_H; y++) memcpy(dst + y * FPS_W, px + (FPS_H - 1 - y) * FPS_W, FPS_W * 4);
            DkCopyBuf src = {dkMemBlockGetGpuAddr(g_fps_mem), 0, 0};
            DkImageRect r = {0, 0, 0, FPS_W, FPS_H, 1};
            dkCmdBufCopyBufferToImage(g_cmd, &src, &fv, &r, 0);
        }
    }
    if (g_menu_open) {
        DkImageView pv;
        dkImageViewDefaults(&pv, &g_panel_img);
        const u32* px = port_menu_panel();
        if (px) {   // rows bottom to top, like the screens (the output is shown upside down)
            u32* dst = (u32*)dkMemBlockGetCpuAddr(g_panel_mem);
            for (u32 y = 0; y < PANEL_H; y++) memcpy(dst + y * PANEL_W, px + (PANEL_H - 1 - y) * PANEL_W, PANEL_W * 4);
            DkCopyBuf src = {dkMemBlockGetGpuAddr(g_panel_mem), 0, 0};
            DkImageRect r = {0, 0, 0, PANEL_W, PANEL_H, 1};
            dkCmdBufCopyBufferToImage(g_cmd, &src, &pv, &r, 0);
        }
    }
    if (g_set.show_fps || g_menu_open) {   // the counter (bottom right; not under the menu), or the menu's window over the dimmed picture
        ui_begin();
        if (g_menu_open) {
            ui_piece(-1, 0, 0, FB_W, FB_H, 4, 132.0f / 255.0f);
            ui_piece(7, (FB_W - PANEL_W) / 2, (FB_H - PANEL_H) / 2, PANEL_W, PANEL_H, 5, 1);
        } else ui_piece(4, FB_W - 12 - FPS_W, FB_H - 8 - FPS_H, FPS_W, FPS_H, 5, 1);
        dkCmdBufBarrier(g_cmd, DkBarrier_Fragments, 0);
    }
    // Submit and present, then wait for this list alone, outside the queue lock: waiting for the
    // whole queue under the lock made the game thread stop until the GPU was idle (test 6c).
    DkFence done;
    if (g_pqueue != g_queue && g_gpu_render) { void dkr_wait_latched(DkQueue q, int back); dkr_wait_latched(g_pqueue, back); }
    if (g_interp_wait) { g_interp_wait = 0; if (g_pqueue != g_queue && g_gpu_render) { void dkr_wait_interp(DkQueue q); dkr_wait_interp(g_pqueue); } }
    mutexLock(&g_qlock);
    dkQueueSubmitCommands(g_pqueue, dkCmdBufFinishList(g_cmd));
    dkQueueSignalFence(g_pqueue, &done, false);
    dkQueuePresentImage(g_pqueue, g_swap, slot);
    {   extern volatile unsigned long long msr_display_vsync_ns;
        static unsigned last_c; static int have;
        unsigned c = g_vsync_count; unsigned long long vs = msr_display_vsync_ns, t = msr_now_ns();
        if (vs && fresh && !g_menu_open) {
            if (have) { unsigned st = c - last_c; g_step_hist[st > 4 ? 4 : st]++; }
            double ph = (t - vs) / 1e6; g_phase_n++; g_phase_sum += ph; if (ph > g_phase_max) g_phase_max = ph; if (ph < g_phase_min) g_phase_min = ph;
            have = 1; last_c = c;
        } else have = 0;
    }
    dkQueueFlush(g_pqueue);
    mutexUnlock(&g_qlock);
    dkFenceWait(&done, -1);
    dkCmdBufClear(g_cmd);
    if (g_out_shot == 2 && g_burst_on == 2) {
        g_out_shot = 0; g_burst_on = 0;
        const u32* src = (const u32*)dkMemBlockGetCpuAddr(g_out_mem);
        armDCacheFlush((void*)src, FB_W * FB_H * 4);
        const u32* rows = src + (FB_H - BURST_ROWS - g_burst_top) * FB_W;
        memcpy(g_ring + (size_t)(g_ring_n % 24) * BURST_ROWS * FB_W * 4, rows, BURST_ROWS * FB_W * 4);
        // a grid of 80 by 30 cells, four samples of green each
        unsigned short* gr = g_ring_grid[g_ring_n % 3];
        for (int cy = 0; cy < 30; cy++) for (int cx = 0; cx < 80; cx++) {
            const u32* q = rows + (cy * 16 + 4) * FB_W + cx * 16 + 4;
            gr[cy * 80 + cx] = (unsigned short)(((q[0] >> 8) & 0xFF) + ((q[8] >> 8) & 0xFF) + ((q[8 * FB_W] >> 8) & 0xFF) + ((q[8 * FB_W + 8] >> 8) & 0xFF));
        }
        g_ring_n++;
        if (g_ring_pending) {
            if (++g_ring_pending > 12) {
                extern int interp_drawlog; void interp_drawlog_flush(void);
                interp_drawlog = 0;
                char path[300];
                if (g_burst_files) snprintf(path, sizeof path, "%s/burst%d.raw", g_run_dir, g_burst_files);
                else snprintf(path, sizeof path, "%s/burst.raw", g_run_dir);
                g_burst_files++;
                FILE* f = fopen(path, "wb");
                if (f) { for (int i = 0; i < 24; i++) fwrite(g_ring + (size_t)((g_ring_n + i) % 24) * BURST_ROWS * FB_W * 4, 1, (size_t)BURST_ROWS * FB_W * 4, f); fclose(f); }
                interp_drawlog_flush();
                { extern unsigned interp_frames; msr_receipt("test: ring of 24 output pictures saved (burst file %d; in-between pictures so far %u)", g_burst_files, interp_frames); }
                g_ring_pending = 0; g_ring_n = 0; interp_drawlog = 2;
            }
        } else if (g_ring_n >= 24 && g_ring_armed && msr_now_ns() <= g_ring_armed) {
            // the picture before the newest against the ones on both sides of it
            const unsigned short* v2 = g_ring_grid[(g_ring_n - 1) % 3]; const unsigned short* v1 = g_ring_grid[(g_ring_n - 2) % 3]; const unsigned short* v0 = g_ring_grid[(g_ring_n - 3) % 3];
            // (11-21: things that move set it off, eight files gone before the user reached the
            // waterfall. A cell counts when it stands apart by more than 40 and twice what its two
            // neighbours differ by; nothing counts while a quarter of the picture is moving.)
            int cells = 0, moving = 0, x0 = 80, x1 = 0, y0 = 30, y1 = 0;
            for (int c = 0; c < 2400; c++) {
                int lo = v0[c] < v2[c] ? v0[c] : v2[c], hi = v0[c] > v2[c] ? v0[c] : v2[c];
                int m = 40 + 2 * (hi - lo);
                if (hi - lo > 60) moving++;
                if (v1[c] > hi + m || v1[c] + m < lo) { cells++; int x = c % 80, y = c / 80; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
            }
            if (moving >= 600) cells = 0;
            if (cells < 36 && cells > g_ring_most) g_ring_most = cells;
            if (cells >= 36) {
                extern unsigned interp_frames;
                g_ring_pending = 1;
                msr_receipt("test: a picture stands apart from its neighbours in %d of 2400 cells (columns %d to %d, rows %d to %d from the bottom of the saved rows) at %.1f s, in-between pictures so far %u: ring kept", cells, x0, x1, y0, y1, (msr_now_ns() - g_start_ns) / 1e9, interp_frames);
            }
        }
    }
    if (g_out_shot == 2 && g_burst_on) {
        g_out_shot = 0; g_burst_on = 0;
        const u32* src = (const u32*)dkMemBlockGetCpuAddr(g_out_mem);
        armDCacheFlush((void*)src, FB_W * FB_H * 4);
        memcpy(g_burst + (size_t)g_burst_n * BURST_ROWS * FB_W * 4, src + (FB_H - BURST_ROWS - g_burst_top) * FB_W, BURST_ROWS * FB_W * 4);
        g_burst_n++;
    }
    if (g_burst_want && g_burst_n >= g_burst_want) {
        char path[300];
        if (g_burst_files) snprintf(path, sizeof path, "%s/burst%d.raw", g_run_dir, g_burst_files);
        else snprintf(path, sizeof path, "%s/burst.raw", g_run_dir);
        g_burst_files++;
        FILE* f = fopen(path, "wb");
        if (f) { fwrite(g_burst, 1, (size_t)g_burst_n * BURST_ROWS * FB_W * 4, f); fclose(f); }
        msr_receipt("test: %d output pictures saved (burst file %d, %ux%u each, rows bottom to top)", g_burst_n, g_burst_files, FB_W, BURST_ROWS);
        g_burst_n = 0; g_burst_want = 0;
    }
    if (g_out_shot == 2) {   // rows bottom to top there (the output is shown upside down)
        g_out_shot = 0;
        const u32* src = (const u32*)dkMemBlockGetCpuAddr(g_out_mem);
        armDCacheFlush((void*)src, FB_W * FB_H * 4);
        u8* rgb = malloc(FB_W * FB_H * 3);
        if (rgb) {
            for (u32 y = 0; y < FB_H; y++)
                for (u32 x = 0; x < FB_W; x++) {
                    u32 c = src[(FB_H - 1 - y) * FB_W + x];
                    u8* o = rgb + (y * FB_W + x) * 3;
                    o[0] = c & 0xFF; o[1] = (c >> 8) & 0xFF; o[2] = (c >> 16) & 0xFF;
                }
            // into the Switch's Album (caps:su: RGBA, 1280 x 720, rows top to bottom), else a PNG in the run folder
            static int caps = -1;
            if (caps < 0) caps = R_SUCCEEDED(capssuInitialize()) ? 1 : 0;
            Result cr = (Result)-1;
            if (caps && FB_W == 1280 && FB_H == 720) {
                u32* rgba = (u32*)malloc(FB_W * FB_H * 4);
                if (rgba) {
                    for (u32 y = 0; y < FB_H; y++)
                        for (u32 x = 0; x < FB_W; x++) rgba[y * FB_W + x] = src[(FB_H - 1 - y) * FB_W + x] | 0xFF000000u;
                    cr = capssuSaveScreenShot(rgba, FB_W * FB_H * 4, AlbumReportOption_Enable, AlbumImageOrientation_Unknown0, NULL);
                    free(rgba);
                }
            }
            if (R_SUCCEEDED(cr)) msr_receipt("  picture saved to the Album");
            else {
                char path[300];
                snprintf(path, sizeof path, "%s/%s_screen.png", g_run_dir, g_out_shot_tag);
                int msr_write_png(const char* path, const u8* rgb, u32 w, u32 h);
                msr_write_png(path, rgb, FB_W, FB_H);
                msr_receipt("  picture of the Switch output saved: %s_screen.png (Album: %X)", g_out_shot_tag, cr);
            }
            free(rgb);
        }
    }
    MSR_PERF_END(PERF_PRESENT);
}

// ---- audio: the DSP's 32728 Hz mix, resampled to 48 kHz -----------------------------------------

#define AUD_SAMPLES 1440   // 30 ms per buffer
#define RING (32768 * 2)
static AudioOutBuffer g_abuf[3];
static s16* g_adata[3];

static volatile int g_audio_quit;
// Sound recording: a file record_sound.txt in the game's folder (seconds, default 60, read once and
// deleted) records what goes to audout, 48 kHz stereo, into the run folder as sound.wav.
static s16* g_rec;
static volatile u32 g_rec_n, g_rec_cap;   // in stereo frames
static int g_rec_written;
static void rec_start(void) {
    FILE* f = fopen(DIR "/record_sound.txt", "r");
    if (!f) return;
    int secs = 60;
    if (fscanf(f, "%d", &secs) != 1 || secs < 1 || secs > 300) secs = 60;
    fclose(f);
    remove(DIR "/record_sound.txt");
    g_rec = (s16*)malloc((size_t)secs * 48000 * 4);
    if (g_rec) g_rec_cap = secs * 48000;
    msr_receipt("sound recording: %d s to sound.wav%s", secs, g_rec ? "" : " (no memory)");
}
static void rec_write(const char* dir) {
    if (!g_rec || g_rec_written || !g_rec_n) return;
    g_rec_written = 1;
    char path[160];
    snprintf(path, sizeof path, "%s/sound.wav", dir);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    u32 bytes = g_rec_n * 4, v;
    u16 h;
    fwrite("RIFF", 1, 4, f); v = 36 + bytes; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); h = 1; fwrite(&h, 2, 1, f); h = 2; fwrite(&h, 2, 1, f);
    v = 48000; fwrite(&v, 4, 1, f); v = 48000 * 4; fwrite(&v, 4, 1, f);
    h = 4; fwrite(&h, 2, 1, f); h = 16; fwrite(&h, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f); fwrite(g_rec, 4, g_rec_n, f);
    fclose(f);
    msr_receipt("sound recording: %.1f s written to sound.wav", g_rec_n / 48000.0);
}
// The in-between pictures' thread (gpu/interp.c): core 2, between the audio thread and the compiler.
static void interp_thread_setup(void) {
    if (g_cores_on) {
        msr_pin_core(2);
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2A);
    }
    msr_receipt("threads: in-between pictures on core %d", svcGetCurrentProcessorNumber());
}
static pthread_t g_game_th;
static int g_audio_started;
static pthread_t g_audio_th;
static void* audio_thread(void* arg) {
    (void)arg;
    if (g_cores_on) {
        msr_pin_core(2);
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x28);   // ahead of the compiler (0x2C) on core 2
    }
    msr_receipt("threads: audio on core %d", svcGetCurrentProcessorNumber());
    u32 size = (AUD_SAMPLES * 4 + 0xFFF) & ~0xFFFu;
    for (int k = 0; k < 3; k++) {
        g_adata[k] = (s16*)memalign(0x1000, size);
        memset(g_adata[k], 0, size);
        g_abuf[k].buffer = g_adata[k];
        g_abuf[k].buffer_size = size;
        g_abuf[k].data_size = AUD_SAMPLES * 4;
        g_abuf[k].data_offset = 0;
        audoutAppendAudioOutBuffer(&g_abuf[k]);
    }
    stretch_reset();
    stretch_start_near(msr_audio_write);
    while (!g_audio_quit) {
        AudioOutBuffer* done = 0;
        u32 n = 0;
        audoutWaitPlayFinish(&done, &n, 100000000ull);   // 0.1 s: the quit is noticed
        if (!done) continue;
        // stretched to the game's speed (no crackle in slowdowns), then resampled to 48 kHz
        stretch_fill((s16*)done->buffer, AUD_SAMPLES, 48000.0, msr_audio_ring, RING, msr_audio_write);
        if (g_rec && g_rec_n < g_rec_cap) {
            u32 k = g_rec_cap - g_rec_n < AUD_SAMPLES ? g_rec_cap - g_rec_n : AUD_SAMPLES;
            memcpy(g_rec + 2 * g_rec_n, done->buffer, k * 4);
            g_rec_n += k;
        }
        audoutAppendAudioOutBuffer(done);
    }
    return 0;
}

// ---- input ------------------------------------------------------------------------------------------

static void audio_start(void) {
    if (R_SUCCEEDED(audoutInitialize()) && R_SUCCEEDED(audoutStartAudioOut())) {
        rec_start();
        g_audio_started = pthread_create(&g_audio_th, 0, audio_thread, 0) == 0;
    } else msr_receipt("audio: audout did not start");
}

static PadState g_pad, g_pad_two;
enum { COOP_STICK_CENTER = (156u << 21) | (156u << 12) };
static atomic_uint g_coop_pad = COOP_STICK_CENTER;
extern s16 msr_luigi_circle_x, msr_luigi_circle_y;
int msr_coop_has_players(void);
int msr_coop_credits_steering(void);
void msr_coop_set_revive_a(unsigned held);
void msr_request_reserve(unsigned player);
void msr_coop_set_second_pad_buttons(u32 buttons);
int msr_coop_telescope_player_two(void);

// Called on the game thread with the latest player-two sample from the Switch input loop.
void msr_nx_update_coop_input(u32 primary, int picker_owns_input) {
    int playing = !picker_owns_input && (msr_coop_has_players() || msr_coop_credits_steering());
    u32 sample = playing ? atomic_load_explicit(&g_coop_pad, memory_order_relaxed) : COOP_STICK_CENTER;
    u32 actions = sample & 0xFFFu;
    msr_luigi_circle_x = (int)((sample >> 12) & 0x1FFu) - 156;
    msr_luigi_circle_y = (int)((sample >> 21) & 0x1FFu) - 156;
    msr_coop_set_second_pad_buttons(actions);
    msr_coop_set_revive_a(playing ? ((primary & 1u) | ((actions & 1u) << 1)) : 0);
}

static void input_update_primary_pad(void) {
    static int players = 1;
    int count = msr_player_picker_players();
    if (players != count) {
        players = count;
        if (count == 2) padInitialize(&g_pad, HidNpadIdType_No1);
        else padInitializeDefault(&g_pad);
    }
    padUpdate(&g_pad);
}

// Single Joy-Cons report their physical buttons and stick axes in upright orientation.
static u64 input_pad_controls(const PadState* pad, HidAnalogStickState* stick) {
    u64 held = padGetButtons(pad);
    u32 style = padGetStyleSet(pad);
    *stick = padGetStickPos(pad, 0);
    if (style != HidNpadStyleTag_NpadJoyLeft && style != HidNpadStyleTag_NpadJoyRight) return held;

    u64 buttons = held & (HidNpadButton_Plus | HidNpadButton_Minus);
    if (held & HidNpadButton_AnySL) buttons |= HidNpadButton_L;
    if (held & HidNpadButton_AnySR) buttons |= HidNpadButton_R;
    if (style == HidNpadStyleTag_NpadJoyLeft) {
        *stick = (HidAnalogStickState){-stick->y, stick->x};
        if (held & HidNpadButton_StickL) buttons |= HidNpadButton_StickL;
        if (held & HidNpadButton_Down) buttons |= HidNpadButton_A;
        if (held & HidNpadButton_Right) buttons |= HidNpadButton_B;
        if (held & HidNpadButton_Left) buttons |= HidNpadButton_X;
        if (held & HidNpadButton_Up) buttons |= HidNpadButton_Y;
    } else {
        HidAnalogStickState right = padGetStickPos(pad, 1);
        *stick = (HidAnalogStickState){right.y, -right.x};
        if (held & HidNpadButton_StickR) buttons |= HidNpadButton_StickL;
        if (held & HidNpadButton_X) buttons |= HidNpadButton_A;
        if (held & HidNpadButton_A) buttons |= HidNpadButton_B;
        if (held & HidNpadButton_Y) buttons |= HidNpadButton_X;
        if (held & HidNpadButton_B) buttons |= HidNpadButton_Y;
    }
    return buttons;
}

static int input_poll_second_pad(void) {
    padUpdate(&g_pad_two);
    HidAnalogStickState stick;
    u64 held = input_pad_controls(&g_pad_two, &stick);
    int active = !g_menu_open && msr_player_picker_players() == 2 && !msr_player_picker_selection();
    // Use the physical triggers as possible reserve bindings on sideways Joy-Cons too.
    u64 reserve_buttons = held | (padGetButtons(&g_pad_two) & (HidNpadButton_ZL | HidNpadButton_ZR));
    int reserve = port_menu_player_two_reserve(reserve_buttons, active);
    if (g_menu_open) {
        atomic_store_explicit(&g_coop_pad, COOP_STICK_CENTER, memory_order_relaxed);
        return 0;
    }
    int x = stick.x * 156 / 32767, y = stick.y * 156 / 32767;
    int dx = !!(held & HidNpadButton_Right) - !!(held & HidNpadButton_Left);
    int dy = !!(held & HidNpadButton_Up) - !!(held & HidNpadButton_Down);
    if (dx || dy) {
        int length = dx && dy ? 110 : 156;
        x = dx * length;
        y = dy * length;
    }
    u32 actions = port_menu_player_two_actions(held);
    u32 sample = (u32)(y + 156) << 21 | (u32)(x + 156) << 12 | actions;
    atomic_store_explicit(&g_coop_pad, sample, memory_order_relaxed);
    return reserve;
}

static void input_configure_coop(void) {
    HidLaControllerSupportArg arg;
    HidLaControllerSupportResultInfo result = {0};
    hidLaCreateControllerSupportArg(&arg);
    arg.hdr.player_count_min = arg.hdr.player_count_max = 2;
    // Ask for a fresh assignment even if two controllers were already connected.
    arg.hdr.enable_take_over_connection = 0;

    extern volatile int sched_pause_request;
    msr_buttons = 0;
    msr_circle_x = msr_circle_y = 0;
    msr_touch_down = 0;
    atomic_store_explicit(&g_coop_pad, COOP_STICK_CENTER, memory_order_relaxed);
    sched_pause_request = 1;
    Result rc = hidLaShowControllerSupport(&result, &arg);
    int confirmed = R_SUCCEEDED(rc) && result.player_count == 2;
    msr_player_picker_finish_controller_setup(confirmed);
    sched_pause_request = 0;
    msr_receipt("controller setup: %s, %d controllers (result %X)",
                confirmed ? "assigned players 1 and 2" : "returned to player picker", result.player_count, rc);
}
static char g_run_dir[128];
// The shader pack, built into msr.nro by tools/switch/nxbuild.sh when the build has one.
extern const u8 msr_pack_data[] __attribute__((weak));
extern const u8 msr_pack_end[] __attribute__((weak));
// The fragment configurations the pack was made from (fs.bin), for the start-up self-test.
extern const u8 msr_fsrec_data[] __attribute__((weak));
extern const u8 msr_fsrec_end[] __attribute__((weak));

int msr_write_png(const char* path, const u8* rgb, u32 w, u32 h);
static u32 g_shot_buf[400 * 240];
static u8 g_shot_rgb[400 * 240 * 3];
static void convert_screen(int screen, u32* out, int flip);
// Both screens as the game drew them, straight from its framebuffers.
static void save_shots(const char* tag) {
    for (int sc = 0; sc < 2; sc++) {
        u32 W = sc ? 320 : 400;
        if (g_gpu_render) {   // what present() last put up (rows bottom to top there)
            const u32* src = g_upload + (sc ? 400 * 240 : 0);
            for (u32 y = 0; y < 240; y++) memcpy(g_shot_buf + y * W, src + (239 - y) * W, W * 4);
        } else convert_screen(sc, g_shot_buf, 0);
        for (u32 i = 0; i < W * 240; i++) {
            g_shot_rgb[i * 3] = g_shot_buf[i] & 0xFF;
            g_shot_rgb[i * 3 + 1] = (g_shot_buf[i] >> 8) & 0xFF;
            g_shot_rgb[i * 3 + 2] = (g_shot_buf[i] >> 16) & 0xFF;
        }
        char path[300];
        snprintf(path, sizeof path, "%s/%s_%s.png", g_run_dir, tag, sc ? "bottom" : "top");
        msr_write_png(path, g_shot_rgb, W, 240);
    }
    msr_receipt("  pictures saved: %s_top.png, %s_bottom.png", tag, tag);
    snprintf(g_out_shot_tag, sizeof g_out_shot_tag, "%s", tag);
    g_out_shot = 1;   // and the output, at the next present
}

// Clock speeds as the system has them now (sys-clk changes included).
static void clocks(u32* cpu, u32* gpu, u32* mem) {
    *cpu = *gpu = *mem = 0;
    if (hosversionAtLeast(8, 0, 0)) {
        static int ok = -1;
        if (ok < 0) ok = R_SUCCEEDED(clkrstInitialize());
        if (!ok) return;
        PcvModuleId ids[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
        u32* outs[3] = {cpu, gpu, mem};
        for (int k = 0; k < 3; k++) {
            ClkrstSession s;
            if (R_SUCCEEDED(clkrstOpenSession(&s, ids[k], 3))) {
                clkrstGetClockRate(&s, outs[k]);
                clkrstCloseSession(&s);
            }
        }
    } else {
        static int ok = -1;
        if (ok < 0) ok = R_SUCCEEDED(pcvInitialize());
        if (!ok) return;
        pcvGetClockRate(PcvModule_CpuBus, cpu);
        pcvGetClockRate(PcvModule_GPU, gpu);
        pcvGetClockRate(PcvModule_EMC, mem);
    }
}
static UEvent g_shown_ev;
// The display's refreshes, for the VBlank lock (hle_hid_gsp.c): a thread waits on the display's
// vsync event and notes the time. vsync_lock_off.txt in the game folder turns the lock off.
static int g_vsync_on;
static volatile int g_vsync_quit;
static Thread g_vsync_th;
static Event g_vsync_ev;
static void vsync_thread(void* arg) {
    (void)arg;
    extern volatile unsigned long long msr_display_vsync_ns;
    while (!g_vsync_quit)
        if (R_SUCCEEDED(eventWait(&g_vsync_ev, 100000000ull))) { msr_display_vsync_ns = msr_now_ns(); g_vsync_count++; }
    msr_display_vsync_ns = 0;
}
static void vsync_start(void) {
    FILE* f = fopen(DIR "/vsync_lock_off.txt", "r");
    if (f) { fclose(f); msr_receipt("display lock: off (vsync_lock_off.txt)"); return; }
    if (!g_vdisp_ok) { msr_receipt("display lock: no display"); return; }
    Result rc = viGetDisplayVsyncEvent(&g_vdisp, &g_vsync_ev);
    if (R_FAILED(rc)) { msr_receipt("display lock: no vsync event (%X)", rc); return; }
    if (R_FAILED(threadCreate(&g_vsync_th, vsync_thread, 0, 0, 0x4000, 0x2A, 2))) return;
    threadStart(&g_vsync_th);
    g_vsync_on = 1;
    msr_receipt("display lock: on (VBlanks follow the display's refresh)");
}
static void vsync_stop(void) {
    if (!g_vsync_on) return;
    g_vsync_quit = 1;
    threadWaitForExit(&g_vsync_th);
    threadClose(&g_vsync_th);
    eventClose(&g_vsync_ev);
}
static void shown_signal(void) { ueventSignal(&g_shown_ev); }

static void input_poll(void) {
    input_update_primary_pad();
    HidAnalogStickState s;
    u64 k = input_pad_controls(&g_pad, &s);
    u32 b = port_menu_input(k);   // the port menu's button mapping (0 while the menu is open)
    int second_reserve = input_poll_second_pad();
    int first_reserve = port_menu_beam_request();
    if (!g_menu_open && !msr_player_picker_selection() && (first_reserve || second_reserve))
        msr_request_reserve(first_reserve ? 1u : 2u);
    // ZL + ZR + minus held for a second: capture the next frame for the reference renderer
    {
        static unsigned long long held_since;
        static int fired;
        u64 combo = HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Minus;
        if ((k & combo) == combo) {
            unsigned long long t = msr_now_ns();
            if (!held_since) held_since = t;
            if (!fired && t - held_since >= 1000000000ull) {   // a second by the clock (test 7 counted loops)
                fired = 1;
                static int nth;
                char path[300];
                snprintf(path, sizeof path, "%s/capture%d.bin", g_run_dir, ++nth);
                void msr_capture_request(const char* path);
                msr_capture_request(path);
                msr_receipt("input: frame capture requested (%s)", path);
            }
        } else { held_since = 0; fired = 0; }
    }
    // the first presses go to the receipt, to check that the game is being told about them
    static u32 last_b;
    static unsigned logged;
    if (b != last_b && logged < 60) {
        logged++;
        msr_receipt("input: buttons %03X at %.1f s (game has shown %u top-screen pictures)", b,
                    (msr_now_ns() - g_start_ns) / 1e9, msr_fb[0].swaps);
    }
    last_b = b;
    msr_buttons = b;
    msr_circle_x = g_menu_open ? 0 : (s16)(s.x * 156 / 32767);
    msr_circle_y = g_menu_open ? 0 : (s16)(s.y * 156 / 32767);
    if (g_set.scheme && !g_menu_open) {   // Switch control scheme: the D-pad moves too (a full tilt of the Circle Pad)
        int dxp = !!(k & HidNpadButton_Right) - !!(k & HidNpadButton_Left), dyp = !!(k & HidNpadButton_Up) - !!(k & HidNpadButton_Down);
        if (dxp || dyp) { int k = dxp && dyp ? 110 : 156; msr_circle_x = (s16)(dxp * k); msr_circle_y = (s16)(dyp * k); }
    }
    {   // motion: the controller in use (the console in handheld, a Pro Controller, the right
        // Joy-Con of a pair) as the 3DS gyroscope and accelerometer. Switch: angular velocity in
        // turns a second, acceleration in g; x to the right, y to the top, z out of the screen, as
        // the 3DS's when held the same way. Port menu: off, on, on with pitch and yaw inverted.
        static int started;
        static HidSixAxisSensorHandle hh, full, dual[2];
        if (!started) {
            started = 1;
            hidGetSixAxisSensorHandles(&hh, 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
            hidGetSixAxisSensorHandles(&full, 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
            hidGetSixAxisSensorHandles(dual, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
            hidStartSixAxisSensor(hh); hidStartSixAxisSensor(full); hidStartSixAxisSensor(dual[0]); hidStartSixAxisSensor(dual[1]);
        }
        extern s16 msr_gyro[3], msr_accel[3];
        HidSixAxisSensorState st = {0};
        u32 style = padGetStyleSet(&g_pad);
        HidSixAxisSensorHandle h = padIsHandheld(&g_pad) ? hh : (style & HidNpadStyleTag_NpadFullKey) ? full : dual[1];
        if (msr_coop_telescope_player_two()) {
            // The viewer's own controller supplies motion while using the binoculars.
            static u32 previous_style;
            static HidSixAxisSensorHandle viewer_handle;
            u32 second_style = padGetStyleSet(&g_pad_two);
            if (second_style != previous_style) {
                if (viewer_handle.type_value) hidStopSixAxisSensor(viewer_handle);
                previous_style = second_style;
                viewer_handle.type_value = 0;
                int count = second_style == HidNpadStyleTag_NpadJoyDual ? 2 : 1;
                HidSixAxisSensorHandle handles[2] = {0};
                if (second_style && R_SUCCEEDED(hidGetSixAxisSensorHandles(handles, count, HidNpadIdType_No2, second_style))) {
                    viewer_handle = handles[count - 1];
                    if (R_FAILED(hidStartSixAxisSensor(viewer_handle))) viewer_handle.type_value = 0;
                }
            }
            h = viewer_handle;
        }
        if (g_set.motion && !g_menu_open && h.type_value && hidGetSixAxisSensorStates(h, &st, 1)) {
            float inv = g_set.motion == 2 ? -1.f : 1.f;
            // sensitivity (port menu: Low 0.3, Medium 0.6, High 1.0, the 3DS's own scale) and a dead
            // zone of 2 degrees a second: a Switch moves in the hands far more than a 3DS (user: "far
            // too sensitive" at 1.0)
            static const float k_sens[3] = {0.3f, 0.6f, 1.0f};
            float sens = k_sens[g_set.motion_sens < 3 ? g_set.motion_sens : 0];
            float dps[3] = {st.angular_velocity.x * -360.f * inv, st.angular_velocity.y * 360.f * inv, st.angular_velocity.z * 360.f};   // (x, tilting up and down: the other way round from the Switch's; user 11-15: "up/down are inverted")
            for (int k = 0; k < 3; k++) {
                float a = fabsf(dps[k]);
                dps[k] = a < 2.f ? 0.f : (dps[k] > 0 ? a - 2.f : 2.f - a) * sens;
            }
            float g[3] = {st.acceleration.x, st.acceleration.y, st.acceleration.z};
            for (int k = 0; k < 3; k++) {
                float r = dps[k] * 14.375f, a = g[k] * 512.f;
                msr_gyro[k] = (s16)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
                msr_accel[k] = (s16)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
            }
        } else {
            msr_gyro[0] = msr_gyro[1] = msr_gyro[2] = 0;
            msr_accel[0] = msr_accel[2] = 0; msr_accel[1] = -512;   // at rest, held upright
        }
    }
    {   // rumble: started by the game's sounds (hle_hid_gsp.c msr_se_played), stopped after its length;
        // both motors of the controller in use (the console's in handheld, a Pro Controller, a pair)
        static int inited;
        static HidVibrationDeviceHandle vh[2], vf[2], vd[2];
        if (!inited) {
            inited = 1;
            hidInitializeVibrationDevices(vh, 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
            hidInitializeVibrationDevices(vf, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
            hidInitializeVibrationDevices(vd, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
        }
        extern volatile float msr_rumble_amp;
        extern volatile unsigned msr_rumble_ms, msr_rumble_seq;
        static unsigned seen;
        static u64 until;
        static int on;
        u64 now = msr_now_ns();
        // only while someone is playing (a button or stick used in the last 5 s): the title
        // screen's demos play by themselves and make the same sounds
        static u64 last_input;
        extern unsigned g_rumble_sent; extern u64 g_rumble_last_input;
        {
            HidAnalogStickState ls = padGetStickPos(&g_pad, 0);
            if (padGetButtons(&g_pad) || ls.x > 6000 || ls.x < -6000 || ls.y > 6000 || ls.y < -6000) last_input = now;
            g_rumble_last_input = last_input;
        }
        {   // test option: sdmc:/switch/sm3dl/rumble_test makes a rumble every 5 s (the sending checked)
            static int test = -1; static u64 next;
            if (test < 0) { struct stat st_; test = stat(DIR "/rumble_test", &st_) == 0; if (test) msr_receipt("test: a rumble every 5 s (rumble_test)"); }
            if (test && now >= next) { next = now + 5000000000ull; msr_rumble_amp = 0.5f; msr_rumble_ms = 200; msr_rumble_seq++; last_input = now; }
        }
        if (msr_rumble_seq != seen) {
            seen = msr_rumble_seq;
            if (g_set.rumble && !g_menu_open && last_input && now - last_input < 5000000000ull) {
                HidVibrationValue v[2];
                for (int k = 0; k < 2; k++) {
                    v[k].amp_low = msr_rumble_amp; v[k].freq_low = 160.0f;
                    v[k].amp_high = msr_rumble_amp * 0.7f; v[k].freq_high = 320.0f;
                }
                u32 style = padGetStyleSet(&g_pad);
                HidVibrationDeviceHandle* h = padIsHandheld(&g_pad) ? vh : (style & HidNpadStyleTag_NpadFullKey) ? vf : vd;
                Result vr = hidSendVibrationValues(h, v, 2);
                g_rumble_sent++;
                static unsigned nlog;
                if (nlog++ < 12) msr_receipt("rumble: sent %.2f for %u ms to the %s (result %X)", msr_rumble_amp, msr_rumble_ms,
                                             padIsHandheld(&g_pad) ? "handheld" : (style & HidNpadStyleTag_NpadFullKey) ? "Pro Controller" : "Joy-Con", vr);
                until = now + msr_rumble_ms * 1000000ull;
                on = 1;
            }
        }
        if (on && now >= until) {
            HidVibrationValue z[2];
            for (int k = 0; k < 2; k++) { z[k].amp_low = 0; z[k].freq_low = 160.0f; z[k].amp_high = 0; z[k].freq_high = 320.0f; }
            hidSendVibrationValues(vh, z, 2); hidSendVibrationValues(vf, z, 2); hidSendVibrationValues(vd, z, 2);
            on = 0;
        }
    }
    // touch screen (handheld): wherever the layout puts the bottom screen
    HidTouchScreenState ts = {0};
    msr_touch_down = 0;
    Rect tr, br;
    port_menu_layout(&tr, &br);
    if (!g_menu_open && br.w && hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
        int x = ((int)ts.touches[0].x - br.x) * 320 / br.w, y = ((int)ts.touches[0].y - br.y) * 240 / br.h;
        if ((int)ts.touches[0].x >= br.x && (int)ts.touches[0].y >= br.y && x < 320 && y < 240) {
            msr_touch_down = 1; msr_touch_x = (u16)x; msr_touch_y = (u16)y;
        }
    }
    if (msr_player_picker_selection()) return;  // The picker only uses real touches.
    {   // both sticks pressed in: a picture of the Switch output now
        static int was;
        u64 held = padGetButtons(&g_pad);
        int both = (held & HidNpadButton_StickL) && (held & HidNpadButton_StickR);
        if ((held & HidNpadButton_StickR) && !(held & HidNpadButton_StickL)) g_burst_go = 1;   // (test: burst.txt "-1 N")
        {   // a file's own screen (Copy, Erase: touch only in the game): X touches Copy, Y Erase; the game
            // asks before it does either
            static u64 xy_was;
            u64 xy = held & (HidNpadButton_X | HidNpadButton_Y), xy_new = xy & ~xy_was;
            xy_was = xy;
            if (xy_new && !g_menu_open && bottom_kind() == BK_INFO) {
                int copy = (xy_new & HidNpadButton_X) != 0;
                g_tap_x = copy ? 97 : 254; g_tap_y = 24; g_luigi_tap = 1;
                msr_receipt("file screen: %s touched (%s)", copy ? "Copy" : "Erase", copy ? "X" : "Y");
            }
        }
        {   // L and R on the World map: the world tab left or right of the open one (the world tabs take
            // only a touch in the game; user 11-23: "a way to bring up the map so I can fast travel
            // between worlds"). L and R still reach the game, which does nothing with them there.
            static u64 lr_was;
            u64 lr = held & (HidNpadButton_L | HidNpadButton_R), lr_new = lr & ~lr_was;
            lr_was = lr;
            if (lr_new && !(lr_new == (HidNpadButton_L | HidNpadButton_R)) && !g_menu_open && bottom_is_map()) {
                int tab = map_world_tab(), to = tab + ((lr_new & HidNpadButton_R) ? 1 : -1);
                if (tab >= 0 && to >= 0 && to < 8) {
                    g_tap_x = 20 + 40 * to; g_tap_y = 22; g_luigi_tap = 1;
                    msr_receipt("world map: %s, world tab %d touched (tab %d was open)", (lr_new & HidNpadButton_R) ? "R" : "L", to + 1, tab + 1);
                } else msr_receipt("world map: %s, no tab touched (open tab %d)", (lr_new & HidNpadButton_R) ? "R" : "L", tab + 1);
            }
        }
        {   // left stick click on its own (released without the right stick) on the World map: a tap on
            // the bottom screen's Mario/Luigi button (LayoutData/ButtonLuigi: 48x48 at 132,-72 from the
            // centre), so the character can be changed without the touch screen
            static int ls_down, ls_spoiled;
            if (held & HidNpadButton_StickL) { if (!ls_down) { ls_down = 1; ls_spoiled = 0; } if (held & HidNpadButton_StickR) ls_spoiled = 1; }
            else if (ls_down) {
                ls_down = 0;
                if (!ls_spoiled && !g_menu_open) {
                    int row = -1;
                    if (bottom_is_map()) { g_tap_x = 292; g_tap_y = 190; g_luigi_tap = 1; msr_receipt("left stick click: World map, Mario/Luigi button touched"); }
                    else if (bottom_is_album()) { g_tap_x = 185; g_tap_y = 214; g_luigi_tap = 1; msr_receipt("left stick click: photo album, Save to SD Card touched"); }
                    else if (bottom_kind() == BK_FILES && (row = files_cursor_row()) >= 0) {
                        g_tap_x = 24; g_tap_y = 37 + 64 * row; g_luigi_tap = 1;
                        msr_receipt("left stick click: file select, file %c's options button touched", 'A' + row);
                    } else msr_receipt("left stick click: nothing to touch here");
                }
            }
        }
        if (both && !was && !g_out_shot) {
            snprintf(g_out_shot_tag, sizeof g_out_shot_tag, "p%03d", (int)((msr_now_ns() - g_start_ns) / 1000000000ull));
            g_out_shot = 1;
            if (g_set.scale && g_debug) {   // and the renderer's own images on the way (dk_pica.c dump_all)
                char pre[200];
                snprintf(pre, sizeof pre, "%s/%s", g_run_dir, g_out_shot_tag);
                void dkr_request_dump(const char* prefix);
                dkr_request_dump(pre);
            }
        }
        was = both;
    }
    // The pointer (single-screen mode): a right stick click shows it over the bottom screen (for its
    // touch buttons: the World map's world tabs and anything else touch-only) or hides it; the right
    // stick moves it, ZL touches there. It goes away 5 s after the last use. The stick alone never
    // brings it up: a nudge or a drifting stick put the bottom screen over courses.
    if (g_set.layout == LAYOUT_TOP_ONLY && !g_menu_open) {
        HidAnalogStickState rs = padGetStickPos(&g_pad, 1);
        float fx = rs.x / 32767.0f, fy = -rs.y / 32767.0f;
        float m = sqrtf(fx * fx + fy * fy);
        u64 now = msr_now_ns();
        u64 held = padGetButtons(&g_pad);
        int zl = (held & HidNpadButton_ZL) && !(held & HidNpadButton_ZR);   // not the capture combo
        static u64 last;
        float dt = last && now - last < 100000000ull ? (now - last) / 1e9f : 0.0f;
        last = now;
        if (g_ptr_toggle) {
            g_ptr_toggle = 0;
            g_ptr_until = now < g_ptr_until ? 0 : now + 5000000000ull;
        }
        if (m > 0.2f && now < g_ptr_until) {
            float sp = 360.0f * dt * (m - 0.2f) / 0.8f * (m - 0.2f) / 0.8f / m;   // up to 360 bottom-screen pixels a second, gentle near the centre
            g_ptr_x += fx * sp; g_ptr_y += fy * sp;
            if (g_ptr_x < 0) g_ptr_x = 0;
            if (g_ptr_x > 319) g_ptr_x = 319;
            if (g_ptr_y < 0) g_ptr_y = 0;
            if (g_ptr_y > 239) g_ptr_y = 239;
            g_ptr_until = now + 5000000000ull;
        }
        if (now < g_ptr_until && zl) {
            g_ptr_until = now + 5000000000ull;
            msr_touch_down = 1; msr_touch_x = (u16)g_ptr_x; msr_touch_y = (u16)g_ptr_y;
        }
    }
    {   // Right stick camera (port menu, Controls): the stick's x when the pointer is not showing
        // (os/hle_hid_gsp.c msr_cam_target turns the course camera by it)
        extern volatile float msr_cam_stick, msr_cam_stick_y; extern volatile int msr_cam_mode;
        HidAnalogStickState rs = padGetStickPos(&g_pad, 1);
        int ptr = g_set.layout == LAYOUT_TOP_ONLY && msr_now_ns() < g_ptr_until;
        float ax[2] = {rs.x / 32767.0f, rs.y / 32767.0f}, v[2] = {0, 0};
        for (int k = 0; k < 2; k++) {   // x turns, y lowers (up) or raises the camera (user 11-22: up/down the other way round)
            float a = fabsf(ax[k]);
            if (!g_menu_open && !ptr && g_set.cam && a > 0.2f) { v[k] = (a - 0.2f) / 0.8f; v[k] *= v[k]; if (v[k] > 1) v[k] = 1; if (ax[k] < 0) v[k] = -v[k]; }
            if (g_set.cam_inv) v[k] = -v[k];
        }
        v[1] = -v[1];
        msr_cam_stick = v[0]; msr_cam_stick_y = v[1]; msr_cam_mode = g_set.cam;
    }
    static int lt_frames;   // the Mario/Luigi button (left stick click on the World map, above)
    if (g_luigi_tap && !g_menu_open && !lt_frames) { g_luigi_tap = 0; lt_frames = 1; }
    if (lt_frames) {
        msr_touch_down = 1; msr_touch_x = (u16)g_tap_x; msr_touch_y = (u16)g_tap_y;
        if (++lt_frames > 6) lt_frames = 0;
    }
}

// ---- main -------------------------------------------------------------------------------------------

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    {   // the game's 512 MiB window first, before any thread starts: it has to fit in the stack region
        // of the game the homebrew menu was opened through, which is not always so
        int msr_mem_init(void);
        if (!msr_mem_init()) {   // a plain text screen (no system dialog), + to go back
            consoleInit(NULL);
            printf("\n  SM3DL-nx could not reserve its 512 MiB game memory window.\n\n"
                   "  Open the homebrew menu through a different game (hold R while\n"
                   "  starting a full game) and start SM3DL-nx again.\n\n"
                   "  Press + to go back to the homebrew menu.\n");
            consoleUpdate(NULL);
            PadState p; padConfigureInput(8, HidNpadStyleSet_NpadStandard); padInitializeAny(&p);
            for (int i = 0; i < 60 * 60 && appletMainLoop(); i++) {
                padUpdate(&p);
                if (padGetButtonsDown(&p) & HidNpadButton_Plus) break;
                consoleUpdate(NULL);
            }
            consoleExit(NULL);
            return 1;
        }
    }
    appletLockExit();
    mkdir(DIR, 0777);
    {   // a copy of the save at every start (save_backups/, the last five kept)
        FILE* in = fopen(DIR "/save/GameData.bin", "rb");
        if (in) {
            mkdir(DIR "/save_backups", 0777);
            u64 ts = 0; TimeCalendarTime cal = {0}; TimeCalendarAdditionalInfo ci;   // the console's own date and time zone
            if (R_FAILED(timeGetCurrentTime(TimeType_Default, &ts)) || R_FAILED(timeToCalendarTimeWithMyRule(ts, &cal, &ci))) {
                time_t tt = time(0); struct tm* lt = gmtime(&tt);
                cal.year = lt->tm_year + 1900; cal.month = lt->tm_mon + 1; cal.day = lt->tm_mday; cal.hour = lt->tm_hour; cal.minute = lt->tm_min; cal.second = lt->tm_sec;
            }
            char name[200];
            snprintf(name, sizeof name, DIR "/save_backups/GameData-%04d%02d%02d-%02d%02d%02d.bin", cal.year, cal.month, cal.day, cal.hour, cal.minute, cal.second);
            FILE* out = fopen(name, "wb");
            if (out) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, in)) > 0) fwrite(b, 1, n, out); fclose(out); }
            fclose(in);
            DirHandle* d = opendir(DIR "/save_backups");   // the oldest beyond five go
            if (d) {
                char names[64][64]; int nn = 0; struct dirent* e;
                while ((e = readdir(d)) && nn < 64) if (!strncmp(e->d_name, "GameData-", 9)) snprintf(names[nn++], 64, "%s", e->d_name);
                closedir(d);
                for (int a = 0; a < nn; a++) for (int b2 = a + 1; b2 < nn; b2++) if (strcmp(names[a], names[b2]) > 0) { char t[64]; memcpy(t, names[a], 64); memcpy(names[a], names[b2], 64); memcpy(names[b2], t, 64); }
                for (int a = 0; a + 5 < nn; a++) { char p2[200]; snprintf(p2, sizeof p2, DIR "/save_backups/%s", names[a]); remove(p2); }
            }
        }
    }
    struct stat st;
    msr_full_log = stat(DIR "/fulllog", &st) == 0;   // create this file to get the detailed msr.log
    g_debug = stat(DIR "/debug", &st) == 0;          // create this file for test runs: pictures every 30 s, renderer dumps
    // every launch gets its own folder for the receipt, pictures and anything else it writes
    mkdir(DIR "/switchlogs", 0777);
    int first = 1;
    {   // after the highest run folder there is (the lowest free number reused deleted ones)
        DirHandle* d = opendir(DIR "/switchlogs");
        if (d) {
            struct dirent* e;
            int v;
            while ((e = readdir(d)))
                if (sscanf(e->d_name, "run%d", &v) == 1 && v + 1 > first) first = v + 1;
            closedir(d);
        }
    }
    for (int n = first; n < 100000; n++) {
        snprintf(g_run_dir, sizeof g_run_dir, DIR "/switchlogs/run%03d", n);
        if (mkdir(g_run_dir, 0777) == 0) {
            if (!g_debug && n > 10) {   // keep the last ten runs' logs, not every run's
                char old[160], f[300];
                snprintf(old, sizeof old, DIR "/switchlogs/run%03d", n - 10);
                DirHandle* d = opendir(old);
                if (d) {
                    struct dirent* e;
                    while ((e = readdir(d))) {
                        if (e->d_name[0] == '.') continue;
                        snprintf(f, sizeof f, "%s/%s", old, e->d_name);
                        remove(f);
                    }
                    closedir(d);
                    rmdir(old);
                }
            }
            break;
        }
    }
    msr_log_open(g_run_dir);
    int cpu_render = stat(DIR "/cpurender", &st) == 0;   // create this file to draw with the CPU reference renderer
    msr_receipt("SM3DL-nx (MSR-nx " MSR_VERSION " base) (%s)", cpu_render ? "CPU reference renderer" : "deko3d PICA renderer");
    snprintf(msr_save_dir, sizeof msr_save_dir, DIR "/save");
    sched_realtime = 1;
    { extern size_t sched_thread_stack; sched_thread_stack = 4u << 20; }
    msr_time_limit_ns = ~0ull;
    msr_svc_limit = ~0u;

    {   // The frame plan (gpu/frame_plan.c) skips GPU work it judges unseen; tuned on Metroid, in
        // SM3DL it now and then skipped top-screen draws, and the top picture then showed what the
        // shared render target last held (the bottom screen). Off until it is checked on SM3DL.
        void fp_set_enabled(int on);
        fp_set_enabled(0);
        msr_receipt("gpu: frame plan off");
    }
    port_menu_init(DIR "/settings.ini");
    padConfigureInput(2, HidNpadStyleSet_NpadStandard);
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
    padInitializeDefault(&g_pad);
    padInitialize(&g_pad_two, HidNpadIdType_No2);
    msr_player_picker_enable();
    hidInitializeTouchScreen();
    mutexInit(&g_qlock);
    display_init();
    if (!cpu_render) {
        dkr_init(g_dev, g_queue, &g_qlock);
        void dkr_load_pack(const u8* data, size_t size, const char* new_path, const char* fs_new_path);
        char vs_new[300], fs_new[300];
        snprintf(vs_new, sizeof vs_new, "%s/vs_new.bin", g_run_dir);
        snprintf(fs_new, sizeof fs_new, "%s/fs_new.bin", g_run_dir);
        dkr_load_pack(msr_pack_data, msr_pack_data ? (size_t)(msr_pack_end - msr_pack_data) : 0, vs_new, fs_new);
        {   // gpu_profile.txt (test runs): time every draw from that second on (dk_pica.c)
            FILE* pf = fopen(DIR "/gpu_profile.txt", "r");
            double at;
            if (pf) { if (fscanf(pf, "%lf", &at) == 1) { void dkr_profile_arm(double); dkr_profile_arm(at); } fclose(pf); }
            pf = fopen(DIR "/gpu_aniso.txt", "r");
            if (pf) { extern float dkr_aniso; if (fscanf(pf, "%f", &dkr_aniso) == 1) msr_receipt("gpu: HD textures' anisotropic filtering %.0fx (gpu_aniso.txt)", dkr_aniso); fclose(pf); }
        }
        void dkr_compiler_init(const char* cache_dir);
        dkr_compiler_init(DIR "/shadercache4");   // 4: fog; 3: the signed lighting table lookup (pica_fsh.glsl lut_at); 2: fragment shaders with the values unpacked per draw
        void dkr_selftest(const u8* rec, size_t size, const char* png_path);
        char st_png[300];
        snprintf(st_png, sizeof st_png, "%s/selftest.png", g_run_dir);
        dkr_selftest(msr_fsrec_data, msr_fsrec_data ? (size_t)(msr_fsrec_end - msr_fsrec_data) : 0, st_png);
        void dkr_scaler_selftest(void);
        dkr_scaler_selftest();
        {   // mip_test.txt (tests): textures of several shapes and their mip levels (dk_pica.c)
            FILE* mf = fopen(DIR "/mip_test.txt", "r");
            if (mf) { fclose(mf); void dkr_mip_selftest(void); dkr_mip_selftest(); }
        }
        g_gpu_render = 1;
    }
    {   // how the game runs
        {   // the game's right-eye pass is left out (os/hle_hid_gsp.c); right_eye.txt keeps it (for comparisons)
            extern int msr_no_right_eye;
            FILE* f = fopen(DIR "/right_eye.txt", "r");
            if (f) fclose(f);
            msr_no_right_eye = f == 0;
            msr_receipt("right eye: the game %s", msr_no_right_eye ? "does not build it" : "builds it, the renderer skips it (right_eye.txt)");
        }
        {   // in-between pictures are drawn on a thread of their own (gpu/interp.c); interp_sync.txt keeps them on the game's core (for comparisons)
            extern int interp_async; extern void (*interp_thread_hook)(void);
            FILE* f = fopen(DIR "/interp_sync.txt", "r");
            if (f) fclose(f);
            interp_async = f == 0;
            interp_thread_hook = interp_thread_setup;
            msr_receipt("60 fps: in-between pictures are drawn %s", interp_async ? "on their own thread" : "on the game's core (interp_sync.txt)");
        }
        {   // threads_default.txt in the game folder keeps the default layout (for comparisons)
            FILE* f = fopen(DIR "/threads_default.txt", "r");
            if (f) { fclose(f); g_cores_on = 0; }
        }
        if (g_cores_on) msr_game_core = 1;
        msr_pin_core(0);
        msr_receipt("threads: main on core %d, layout %s", svcGetCurrentProcessorNumber(), g_cores_on ? "pinned" : "default");
    }

    g_main_cpu = msr_boot(DIR);
    if (!g_main_cpu) {
        msr_log_close();
        appletUnlockExit();
        return 1;
    }
    swapchain_init();
    vsync_start();
    audio_start();
    ueventCreate(&g_shown_ev, true);   // auto-clear: one wake per signal
    { extern void (*msr_shown_hook)(void); msr_shown_hook = shown_signal; }
    void dkr_force_general(int vs, int fs);
    if (g_gpu_render) dkr_force_general(0, 0);   // the shader pack, with the general shaders only for misses
    g_start_ns = msr_now_ns();

    // msr_boot took the baton for the main guest thread on this host thread; the game runs on its
    // own thread with a large stack, so hand the baton over by running it there.
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 16u << 20);
    pthread_t gt;
    void sched_handoff_main(void);
    sched_handoff_main();
    pthread_create(&gt, &at, game_main, 0);
    g_game_th = gt;

    unsigned long long next_report = g_start_ns + 5000000000ull;
    unsigned last_swaps = 0;
    int reports = 0;
    unsigned long long shot_at = g_debug ? g_start_ns + 5000000000ull : 0;
    int pad_hold = 0;
    while (appletMainLoop()) {
        if (msr_player_picker_take_controller_request()) {
            input_configure_coop();
            pad_hold = 1;
        }
        if (pad_hold) {
            input_update_primary_pad();
            padUpdate(&g_pad_two);
            if (!(padGetButtons(&g_pad) | padGetButtons(&g_pad_two))) pad_hold = 0;
        }
        unsigned port_menu_clock_test(void);
        port_menu_clock_test();
        if (!pad_hold) input_poll();
        present();
        unsigned long long now = msr_now_ns();
        if (now >= next_report) {
            // the speed meter: the real 3DS shows up to 60 pictures a second on the top screen
            double secs = (now - next_report + 5000000000ull) / 1e9;
            unsigned sw = msr_fb[0].swaps;
            u32 ccpu, cgpu, cmem;
            clocks(&ccpu, &cgpu, &cmem);
            extern unsigned msr_top_new;
            static unsigned last_new;
            msr_receipt("speed at %.0f s: %.1f new top-screen pictures per second (%.1f refreshes); clocks CPU %u MHz, GPU %u MHz, memory %u MHz",
                        (now - g_start_ns) / 1e9, (msr_top_new - last_new) / secs, (sw - last_swaps) / secs, ccpu / 1000000, cgpu / 1000000,
                        cmem / 1000000);
            last_new = msr_top_new;
            msr_perf_report(secs);
            if (g_pace_n) {
                double m = g_pace_sum / g_pace_n, sd = sqrt(g_pace_sq / g_pace_n - m * m > 0 ? g_pace_sq / g_pace_n - m * m : 0);
                msr_receipt("  pacing: %u different pictures shown %.2f ms apart (spread %.2f ms), %u late", g_pace_n, m, sd, g_pace_late);
                g_pace_n = g_pace_late = 0; g_pace_sum = g_pace_sq = 0;
            }
            {
                extern unsigned msr_vb_n, msr_vb_late;
                extern double msr_vb_sum, msr_vb_sq;
                if (msr_vb_n) {
                    double m = msr_vb_sum / msr_vb_n, v = msr_vb_sq / msr_vb_n - m * m;
                    extern long long msr_vb_phase_err;
                    msr_receipt("  VBlanks to the game: %u, %.2f ms apart (spread %.2f ms), %u over 22 ms; lock to the display %s, off by %.2f ms on average",
                                msr_vb_n, m, sqrt(v > 0 ? v : 0), msr_vb_late, g_vsync_on ? "on" : "off", msr_vb_phase_err / 1e6 / msr_vb_n);
                    msr_vb_n = msr_vb_late = 0; msr_vb_sum = msr_vb_sq = 0; msr_vb_phase_err = 0;
                }
            }
            if (g_phase_n) {
                msr_receipt("  display: pictures handed over %.1f ms after a refresh on average (%.1f to %.1f); refreshes between pictures: none %u, one %u, two %u, three %u, more %u",
                            g_phase_sum / g_phase_n, g_phase_min, g_phase_max, g_step_hist[0], g_step_hist[1], g_step_hist[2], g_step_hist[3], g_step_hist[4]);
                memset(g_step_hist, 0, sizeof g_step_hist); g_phase_n = 0; g_phase_sum = 0; g_phase_max = 0; g_phase_min = 1e9;
            }
            { extern unsigned long long msr_fs_bytes; static unsigned long long b0;
              if (msr_fs_bytes != b0) { unsigned msr_romfs_cache_mb(void); msr_receipt("  file reads: %.1f MB (RomFS cache %u MB)", (msr_fs_bytes - b0) / 1048576.0, msr_romfs_cache_mb()); } b0 = msr_fs_bytes; }
            if (g_rec && g_rec_n >= g_rec_cap) rec_write(g_run_dir);
            {   // the sound: level of the last half second of the mix (the ring the audio thread plays)
                extern s16 msr_audio_ring[];
                extern volatile u32 msr_audio_write;
                const u32 ring = 32768 * 2, n = 16364;
                u32 w = msr_audio_write;
                double sum = 0;
                int peak = 0;
                for (u32 k = 0; k < n && k < w; k++) {
                    u32 p = (w - 1 - k) % ring;
                    int l = msr_audio_ring[2 * p], r = msr_audio_ring[2 * p + 1];
                    sum += (double)l * l + (double)r * r;
                    if (abs(l) > peak) peak = abs(l);
                    if (abs(r) > peak) peak = abs(r);
                }
                msr_receipt("  sound: %u frames mixed so far, last 0.5 s RMS %.0f, peak %d", w / 160,
                            w ? sqrt(sum / (2.0 * (w < n ? w : n))) : 0.0, peak);
            }
            {
                extern unsigned msr_eye_skipped, msr_eye_broken;
                static unsigned s0, b0;
                msr_receipt("  right eye: %u images not drawn, %u times the order changed", msr_eye_skipped - s0, msr_eye_broken - b0);
                s0 = msr_eye_skipped; b0 = msr_eye_broken;
            }
            if (port_menu_clock_test()) msr_receipt("  test clock: set again %u times so far", port_menu_clock_test());
            port_menu_clocks_refresh();
            if (g_gpu_render) {
                void dkr_vs_stats(unsigned* hits, unsigned* misses);
                unsigned h, m;
                dkr_vs_stats(&h, &m);
                msr_receipt("  vertex shaders: %u draws translated, %u on the interpreter", h, m);
                void dkr_fs_stats(unsigned* hits, unsigned* misses, unsigned* waits);
                unsigned wt;
                dkr_fs_stats(&h, &m, &wt);
                msr_receipt("  fragment shaders: %u draws specialized, %u on the general one, %u waited for a compile", h, m, wt);
                void dkr_compile_stats(unsigned* compiled, unsigned* avg_ms, unsigned* max_ms, unsigned* pending);
                unsigned cc, ca, cm, cp;
                dkr_compile_stats(&cc, &ca, &cm, &cp);
                if (cc || cp) msr_receipt("  compiled on the Switch so far: %u (%u ms each on average, longest %u ms), %u in progress", cc, ca, cm, cp);
                void dkr_gpu_times(unsigned* draw_ms, unsigned* vram_ms, unsigned* other_ms);
                unsigned gd, gv, go;
                dkr_gpu_times(&gd, &gv, &go);
                { void dkr_profile_report(void); dkr_profile_report(); }
                msr_receipt("  GPU time: draws %u ms, VRAM work %u ms, elsewhere or idle %u ms", gd, gv, go);
                {   // the game's threads: busy = the period less the time all of them waited
                    extern volatile u64 msr_sched_idle_ns;
                    static u64 idle0, t0;
                    u64 now = msr_now_ns(), idle = msr_sched_idle_ns;
                    if (t0 && now > t0) {
                        double per = (now - t0) / 1e6, busy = per - (idle - idle0) / 1e6;
                        msr_receipt("  game threads busy %.0f ms of %.0f ms (%.0f%%)", busy, per, 100.0 * busy / per);
                        {   extern unsigned long long msr_gx_ns, msr_gx_ns_ready0, msr_gx_ns_ready1;
                            static unsigned long long a, b, c;
                            msr_receipt("    GX commands %.0f ms; another game thread could have run: from the start of the command %.0f ms, by its end %.0f ms",
                                        (msr_gx_ns - a) / 1e6, (msr_gx_ns_ready0 - b) / 1e6, (msr_gx_ns_ready1 - c) / 1e6);
                            a = msr_gx_ns; b = msr_gx_ns_ready0; c = msr_gx_ns_ready1;
                        }
                    }
                    idle0 = idle; t0 = now;
                }
                {
                    extern unsigned dkr_rep_loads, dkr_rep_used, texpack_hits, texpack_misses;
                    extern u64 dkr_rep_ns;
                    extern int texpack_loaded(void);
                    if (texpack_loaded()) msr_receipt("  HD textures: %u loaded in %.1f ms, %u uses; %u textures replaced, %u kept (lookups since start)",
                                                      dkr_rep_loads, dkr_rep_ns / 1e6, dkr_rep_used, texpack_hits, texpack_misses);
                    dkr_rep_loads = dkr_rep_used = 0; dkr_rep_ns = 0;
                }
                if (g_set.drs) {
                    char t[160]; int n = 0;
                    for (int h = 6; h >= 2; h--)
                        if (g_drs_ns[h] > 50000000ull) n += snprintf(t + n, sizeof t - n, "%s%d.%dx %.1f s", n ? ", " : "", h / 2, h & 1 ? 5 : 0, g_drs_ns[h] / 1e9);
                    msr_receipt("  auto resolution: %s; %u changes", n ? t : "-", g_drs_changes);
                    memset(g_drs_ns, 0, sizeof g_drs_ns); g_drs_changes = 0;
                }
                { extern s16 msr_gyro[3], msr_accel[3];
                  msr_receipt("  motion: accelerometer %d %d %d, gyroscope %d %d %d (%s)", msr_accel[0], msr_accel[1], msr_accel[2],
                              msr_gyro[0], msr_gyro[1], msr_gyro[2], g_set.motion ? "the controller's sensor" : "off");
                  extern volatile unsigned msr_rumble_seq;
                  u64 nw = msr_now_ns();
                  msr_receipt("  rumble: %u asked by the game's sounds, %u sent (%s), input %s", msr_rumble_seq, g_rumble_sent, g_set.rumble ? "on" : "off",
                              g_rumble_last_input ? (nw - g_rumble_last_input < 5000000000ull ? "in the last 5 s" : "older") : "none yet"); }
                extern unsigned eye_runs[2], eye_total[2];
                static unsigned er0, er1, et0, et1;
                msr_receipt("  eyes: left %u draws run of %u, right %u run of %u (the frame plan skips the rest)", eye_runs[0] - er0, eye_total[0] - et0,
                            eye_runs[1] - er1, eye_total[1] - et1);
                er0 = eye_runs[0]; er1 = eye_runs[1]; et0 = eye_total[0]; et1 = eye_total[1];
                void dkr_barrier_stats(unsigned* asked, unsigned* done);
                unsigned ba, bd;
                dkr_barrier_stats(&ba, &bd);
                msr_receipt("  GPU barriers: %u recorded of %u asked (GPU sync %s)", bd, ba,
                            g_set.sync == 0 ? "Safe" : g_set.sync == 1 ? "Fewer waits" : "Lean");
                unsigned dkr_ez_stats(void);
                msr_receipt("  early depth: %u draws", dkr_ez_stats());
                { void dkr_wide_stats(unsigned*, unsigned*, unsigned*, unsigned*); unsigned wm, wo, wf, wn; dkr_wide_stats(&wm, &wo, &wf, &wn); if (wm || wo || wf) msr_receipt("  widescreen: %u top draws from the world camera, %u others (squeezed), %u across the whole width, %u corner HUD", wm, wo, wf, wn); }
                void dkr_vram_stats(unsigned* out);
                unsigned vo[9];
                dkr_vram_stats(vo);
                msr_receipt("  VRAM on the GPU: %u fills, %u copies (%u from images), %u transfers (%u from images), %u stores, %u loads, %u texture decodes",
                            vo[0], vo[1] + vo[8], vo[8], vo[2] + vo[7], vo[7], vo[3], vo[4], vo[5]);
                { void dkr_decode_report(void); dkr_decode_report(); }
                { extern unsigned long long pica_words[4]; static unsigned long long l[4];
                  msr_receipt("    command words: %llu registers, %llu float uniform words, %llu shader program words, %llu lighting table words",
                              pica_words[0] - l[0], pica_words[1] - l[1], pica_words[2] - l[2], pica_words[3] - l[3]); memcpy(l, pica_words, sizeof l); }
                { extern unsigned dkr_lut_uploads, dkr_lut_binds; static unsigned lu, lb; msr_receipt("    lighting table sets: %u uploaded, %u bound again from the kept ones", dkr_lut_uploads - lu, dkr_lut_binds - lb); lu = dkr_lut_uploads; lb = dkr_lut_binds; }
                { extern unsigned dkr_decodes_spared; static unsigned l; if (dkr_decodes_spared != l) { msr_receipt("    texture decodes spared (only other bytes of its pages were written): %u", dkr_decodes_spared - l); l = dkr_decodes_spared; } }
                {
                    unsigned dkr_hires_count(void), dkr_shadow_count(void);
                    msr_receipt("  3D screen resolution: %u pictures made at the larger size, %u shown from them, %u at native size; %u textures read at the larger size",
                                dkr_hires_count(), g_hires_shown, g_native_shown, dkr_shadow_count());
                    g_hires_shown = g_native_shown = 0;
                    { extern unsigned dkr_hires_why[4]; msr_receipt("    not made large: shape %u, no scaled target %u, target changed by the CPU %u, cleared %u",
                        dkr_hires_why[0], dkr_hires_why[1], dkr_hires_why[2], dkr_hires_why[3]); memset(dkr_hires_why, 0, sizeof dkr_hires_why); }
                }
                {   // in-between frames (gpu/interp.c)
                    extern unsigned interp_frames, interp_draws, interp_matched, interp_cuts;
                    static unsigned lc;
                    static unsigned lf, ld, lm;
                    extern volatile int interp_on;
                    if (interp_on > 0)
                        msr_receipt("  in-between frames: %u made, %u shown (%u still being drawn at the latch), %u left out at scene changes; %u draws again, %u of them blended",
                                    interp_frames - lf, g_interp_shown, g_interp_late, interp_cuts - lc,
                                    interp_draws - ld, interp_matched - lm);
                    {   // the thread of their own: how long it drew, and how long the game's GPU commands waited for it
                        extern int interp_async; extern unsigned interp_join_waits, interp_async_kicks, interp_no_bottom; extern unsigned long long interp_join_ns, interp_thread_ns;
                        static unsigned lw, lk, lb; static unsigned long long ln, lt;
                        if (interp_async && interp_on > 0)
                            msr_receipt("    on their own thread: %u handed over, drawn in %.0f ms; the game's commands waited %u times, %.1f ms; a new picture held back a refresh for its in-between picture %u times; %u frames without a bottom-screen picture",
                                        interp_async_kicks - lk, (interp_thread_ns - lt) / 1e6, interp_join_waits - lw, (interp_join_ns - ln) / 1e6, g_interp_held, interp_no_bottom - lb);
                        lw = interp_join_waits; lk = interp_async_kicks; lb = interp_no_bottom; ln = interp_join_ns; lt = interp_thread_ns; g_interp_held = 0;
                    }
                    { extern unsigned interp_jumps; static unsigned lj; if (interp_jumps != lj) { msr_receipt("    small values that jumped, kept as in the new frame: %u", interp_jumps - lj); lj = interp_jumps; } }
                    {   extern unsigned interp_pic_stat[4]; static unsigned lp[4];
                        { extern unsigned interp_reads_made; static unsigned lm; msr_receipt("    in-between pictures by outcome: %u blended, %u mostly unpaired, %u equal to their frame; shaders run to see what a draw reads: %u", interp_pic_stat[0] - lp[0], interp_pic_stat[1] - lp[1], interp_pic_stat[2] - lp[2], interp_reads_made - lm); lm = interp_reads_made; }
                        memcpy(lp, interp_pic_stat, sizeof lp); }
                    { extern unsigned interp_far_paired, interp_flat; static unsigned lf, l2; { extern unsigned interp_ord_paired; static unsigned lo; extern unsigned interp_vol_loose, interp_vol_sure, interp_vol_apart; static unsigned ll, ls, la; msr_receipt("    paired although far (nothing else they could be): %u draws, by their place among their kind: %u; interface draws left as they are: %u; shadow passes paired by object: %u, without a partner (as in B): %u, two passes of one blended apart: %u", interp_far_paired - lf, interp_ord_paired - lo, interp_flat - l2, interp_vol_sure - ls, interp_vol_loose - ll, interp_vol_apart - la); lo = interp_ord_paired; ll = interp_vol_loose; ls = interp_vol_sure; la = interp_vol_apart; } lf = interp_far_paired; l2 = interp_flat; }
                    { extern unsigned interp_part_same, interp_part_moved; static unsigned l1, l2; msr_receipt("    particles that went far: %u blended by their speed, %u found in another slot", interp_part_same - l1, interp_part_moved - l2); l1 = interp_part_same; l2 = interp_part_moved; }
                    {   extern unsigned interp_slides, interp_rot_blends; static unsigned ls, lr;
                        if (interp_slides != ls || interp_rot_blends != lr) { msr_receipt("    small values that slid, blended: %u; rotations blended as rotations: %u", interp_slides - ls, interp_rot_blends - lr); ls = interp_slides; lr = interp_rot_blends; }
                        extern int interp_stats; extern unsigned interp_jump_reg[3][96]; extern float interp_jump_ex[3][96][8];
                        static const char* rn[3] = {"sheet cell, kept", "far place, kept", "slide, blended"};
                        for (int rl = 0; rl < 3 && interp_stats; rl++)
                            for (int top = 0; top < 6; top++) {
                                int bi = -1;
                                for (int i = 0; i < 96; i++) if (interp_jump_reg[rl][i] && (bi < 0 || interp_jump_reg[rl][i] > interp_jump_reg[rl][bi])) bi = i;
                                if (bi < 0) break;
                                const float* e = interp_jump_ex[rl][bi];
                                msr_receipt("      %s c%d: %u times, e.g. (%.4f %.4f %.4f %.4f) > (%.4f %.4f %.4f %.4f)", rn[rl], bi, interp_jump_reg[rl][bi], e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
                                interp_jump_reg[rl][bi] = 0;
                            }
                        memset(interp_jump_reg, 0, sizeof(unsigned) * 3 * 96);
                    }
                    { extern unsigned interp_turned; static unsigned lt; if (interp_turned != lt) { msr_receipt("    placed halfway with the new rotation (it turned far): %u draws", interp_turned - lt); lt = interp_turned; } }
                    {   // the frames left out: why their draws found no partner
                        extern unsigned interp_cut_draws, interp_cut_nosig, interp_cut_far, interp_cut_sigfar;
                        static unsigned c0, c1, c2, c3;
                        if (interp_on > 0 && interp_cuts != lc)
                            msr_receipt("    left out: %u draws, %u without a same draw within reach (%u of them with one further away), %u too different",
                                        interp_cut_draws - c0, interp_cut_nosig - c1, interp_cut_sigfar - c3, interp_cut_far - c2);
                        extern float interp_far_reg[96];
                        if (interp_on > 0 && interp_cut_far != c2) {
                            char t[200]; int n = 0;
                            for (int r = 0; r < 5; r++) {
                                int bi = 0;
                                for (int i = 1; i < 96; i++) if (interp_far_reg[i] > interp_far_reg[bi]) bi = i;
                                n += snprintf(t + n, sizeof t - n, " c%d %.1f", bi, interp_far_reg[bi]);
                                interp_far_reg[bi] = -interp_far_reg[bi] - 1;
                            }
                            msr_receipt("    too different, by register:%s", t);
                        }
                        for (int i = 0; i < 96; i++) interp_far_reg[i] = 0;
                        c0 = interp_cut_draws; c1 = interp_cut_nosig; c2 = interp_cut_far; c3 = interp_cut_sigfar;
                    }
                    lf = interp_frames; ld = interp_draws; lm = interp_matched; lc = interp_cuts; g_interp_shown = g_interp_late = 0;
                    extern unsigned long long dkr_tick[8], dkr_tick_live[8];
                    if (dkr_tick[5]) msr_receipt("    replay draws: %llu, per draw %.1f us: setup %.1f, data %.1f, commands %.1f, shaders %.1f",
                        dkr_tick[5], armTicksToNs(dkr_tick[4]) / 1000.0 / dkr_tick[5], armTicksToNs(dkr_tick[0]) / 1000.0 / dkr_tick[5],
                        armTicksToNs(dkr_tick[1]) / 1000.0 / dkr_tick[5], armTicksToNs(dkr_tick[2]) / 1000.0 / dkr_tick[5], armTicksToNs(dkr_tick[3]) / 1000.0 / dkr_tick[5]);
                    if (dkr_tick_live[5]) msr_receipt("    the frame's own draws: %llu, per draw %.1f us: setup %.1f, vertices %.1f, descriptors %.1f, commands %.1f, widescreen class %.1f, shaders %.1f",
                        dkr_tick_live[5], armTicksToNs(dkr_tick_live[4]) / 1000.0 / dkr_tick_live[5], armTicksToNs(dkr_tick_live[0]) / 1000.0 / dkr_tick_live[5],
                        armTicksToNs(dkr_tick_live[7]) / 1000.0 / dkr_tick_live[5],
                        armTicksToNs(dkr_tick_live[1]) / 1000.0 / dkr_tick_live[5], armTicksToNs(dkr_tick_live[2]) / 1000.0 / dkr_tick_live[5],
                        armTicksToNs(dkr_tick_live[6]) / 1000.0 / dkr_tick_live[5], armTicksToNs(dkr_tick_live[3]) / 1000.0 / dkr_tick_live[5]);
                    memset(dkr_tick_live, 0, sizeof dkr_tick_live);
                    memset(dkr_tick, 0, sizeof dkr_tick);
                    extern unsigned dkr_rec_hits, dkr_rec_miss;
                    if (dkr_rec_hits + dkr_rec_miss) msr_receipt("    replay draws using the live draw's data: %u of %u", dkr_rec_hits, dkr_rec_hits + dkr_rec_miss);
                    dkr_rec_hits = dkr_rec_miss = 0;
                }
                static unsigned last_skip, last_total, last_realign;
                extern unsigned fp_realigned;
                msr_receipt("  frame plan: %u of %u GPU operations skipped (right eye and other unseen work), %u realigned",
                            fp_skipped_ops - last_skip, fp_total_ops - last_total, fp_realigned - last_realign);
                last_skip = fp_skipped_ops; last_total = fp_total_ops; last_realign = fp_realigned;
            }
            last_swaps = sw;
            next_report = now + 5000000000ull;
            // pictures of both screens every 30 seconds, for comparing against the reference renderer
            if (++reports % 6 == 0 && g_debug) shot_at = now;
        }
        {   // the top screen mostly white (the white-out): capture that frame, up to twice a run. Off
            // since test 16: the white-out is fixed, the game's own white screens tripped it, and
            // saving the 80 MB capture stalls the game
            static unsigned long long next_check;
            static int auto_caps = 2;
            if (g_gpu_render && auto_caps < 2 && now >= next_check) {
                next_check = now + 1000000000ull;
                unsigned white = 0, total = 0;
                for (u32 y = 8; y < 240; y += 16)
                    for (u32 x = 8; x < 400; x += 16) {
                        u32 c = g_upload[y * 400 + x];
                        if ((c & 0xFF) > 235 && ((c >> 8) & 0xFF) > 235 && ((c >> 16) & 0xFF) > 235) white++;
                        total++;
                    }
                if (white * 10 >= total * 8) {   // 80% of the samples
                    char path[300];
                    snprintf(path, sizeof path, "%s/autocapture%d.bin", g_run_dir, ++auto_caps);
                    void msr_capture_request(const char* path);
                    msr_capture_request(path);
                    msr_receipt("white-out detected (%u of %u samples white): capturing the next frame (%s)", white, total, path);
                    shot_at = now;   // and pictures of both screens
                    next_check = now + 20000000000ull;
                }
            }
        }
        if (g_shot_request) { g_shot_request = 0; shot_at = now + 300000000ull; }   // the pause view: once it has settled
        if (shot_at && now >= shot_at) {
            char tag[48];
            snprintf(tag, sizeof tag, "t%03d", (int)((now - g_start_ns) / 1000000000ull));
            save_shots(tag);
            shot_at = 0;
        }
        if ((padGetButtons(&g_pad) & (HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_L | HidNpadButton_R)) ==
            (HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_L | HidNpadButton_R))
            break;   // L + R + plus + minus: quit
        { extern volatile int port_menu_quit_request; if (port_menu_quit_request) break; }   // a save backup to restore
        // wait for the game's next picture (its VBlank latched one), so each is shown as soon as it
        // is made; 16 ms at most so input and the menu keep going while the game is not drawing.
        // (MSR-nx slept 4 or 16.7 ms here; at 16.7 the pictures came out unevenly.)
        waitSingle(waiterForUEvent(&g_shown_ev), 16000000);
    }
    // Quit: nothing of ours may run once the NRO is unloaded (an instruction abort at a freed
    // address otherwise). The game holds at its next thread switch; audio stops and its thread ends.
    {
        extern volatile int sched_pause_request, sched_parked;
        sched_pause_request = 1;
        for (int k = 0; k < 100 && !sched_parked; k++) svcSleepThread(10000000);
        g_audio_quit = 1;
        if (g_audio_started) { pthread_join(g_audio_th, 0); audoutStopAudioOut(); audoutExit(); }
        msr_receipt("quit: game %s, audio stopped", sched_parked ? "held" : "did not hold within 1 s");
        { void sched_summary(void); if (sched_parked) sched_summary(); }   // what each game thread waits on (a hang at a scene change, 11-22)
        if (sched_parked) {   // test: quit_dump.txt in the game folder, lines "address words" (hex, decimal): those words of game memory
            FILE* qf = fopen(DIR "/quit_dump.txt", "r");
            if (qf) {
                unsigned a, n;
                while (fscanf(qf, "%x %u", &a, &n) == 2) {
                    if (n > 64) n = 64;
                    for (unsigned k = 0; k < n; k += 8) {
                        char line[160]; int o = snprintf(line, sizeof line, "quit dump %08X:", a + 4 * k);
                        for (unsigned j = k; j < n && j < k + 8; j++) o += snprintf(line + o, sizeof line - o, " %08X", rd32(a + 4 * j));
                        msr_receipt("%s", line);
                    }
                }
                fclose(qf);
            }
        }
        rec_write(g_run_dir);
        vsync_stop();
        if (sched_parked) {   // every game thread ends, so none is left to wake into the unloaded NRO
            void sched_shutdown(void);
            sched_shutdown();
            pthread_join(g_game_th, 0);
            { void interp_shutdown(void); interp_shutdown(); }   // the in-between pictures' thread
            msr_receipt("quit: game threads ended");
        }
        extern char port_menu_restore_path[300];
        if (port_menu_restore_path[0]) {   // the chosen save backup back in place, the game stopped
            FILE* in = fopen(port_menu_restore_path, "rb");
            FILE* out = in && sched_parked ? fopen(DIR "/save/GameData.bin", "wb") : 0;
            if (out) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, in)) > 0) fwrite(b, 1, n, out); fclose(out); }
            if (in) fclose(in);
            msr_receipt("quit: save backup %s %s", port_menu_restore_path, out ? "restored" : "NOT restored (the game did not stop)");
        }
    }
    port_menu_clocks_restore();
    msr_receipt("quit");
    msr_log_close();
    appletUnlockExit();
    exit(0);
}
