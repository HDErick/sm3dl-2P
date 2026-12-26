// MSR-nx: the port menu (hold minus): screen layout, CPU clock and button mapping, saved to
// sdmc:/switch/msr/settings.ini. While it is open the game is paused.
#pragma once
#include <switch.h>

enum { LAYOUT_BIG_SMALL, LAYOUT_SIDE, LAYOUT_STACKED, LAYOUT_TOP_ONLY, LAYOUT_COUNT };   // TOP_ONLY: single-screen mode
enum { CLOCK_STOCK, CLOCK_BOOST, CLOCK_COUNT };
#define GPU_COUNT 4
// the 3DS buttons a Switch button can be given to (bit order of msr_buttons)
enum { B3_A, B3_B, B3_SELECT, B3_START, B3_R = 8, B3_L, B3_X, B3_Y };
#define NBIND 9   // the 3DS buttons, then Item box

typedef struct {
    int layout;
    int clock;
    int gpu;           // GPU clock choice (port_menu.c k_gpu_hz), 0 the system's own
    int show_fps;      // the frame counter
    int sync;          // GPU sync: 0 Safe, 1 Fewer waits, 2 Lean (dk_pica.c gpu_barrier)
    int scale;         // resolution scaler for the 3D top screen: 0 1x, 1 1.5x, 2 2x (dk_pica.c g_scale)
    int fps60;         // frame rate: 0 the 3DS's 30, 1 60 (os/sched.c msr_frame_limit_ms)
    int drs;           // automatic resolution: lower the 3D screen's resolution when the GPU is busy (main_nx.c drs_tick)
    int hd;            // HD texture pack (sdmc:/switch/sm3dl/sm3dl_textures.pak) on
    int cheat_lives;   // cheats: lives kept at 99 or more
    int cheat_coins;   // coins kept at 99 (each coin then gives a 1-up)
    int cheat_jump;    // moon jump: 0 off, 1 gentle, 2 strong; hold B to rise (the patch at 0x258EA4)
    int cheat_item;    // item box: 0 the game's own, 1-6 that item, refilled after use
    int wide;          // widescreen (single-screen layout): the top screen 16:9 (dk_pica.c dkr_wide)
    int aa;            // smooth edges: FXAA on the top screen's picture (main_nx.c aa_draw)
    int rumble;        // rumble on some sound effects (hle_hid_gsp.c msr_se_played, main_nx.c)
    int cam;           // right stick camera: 0 off, else on (an analog D-pad turn)
    int cam_inv;       // right stick camera reversed
    int motion_sens;   // motion controls: 0 low, 1 medium, 2 high (the 3DS's own scale)
    int smooth_tex;    // smooth textures: mip levels and anisotropic filtering for the 3D scene at more than 1x
    int scheme;        // control scheme: 0 the 3DS's own (and the button mapping below), 1 Nintendo Switch style
    int hud;           // single screen: the corner HUD (course name, medals, lives, item box)
    int motion;        // motion controls: 0 off, 1 on, 2 on with pitch and yaw the other way (the controller's motion sensor as the 3DS gyroscope and accelerometer)
    int copies;        // GX copies and transfers: 0 from render target images, 1 through VRAM (dk_pica.c img_source)
    u64 bind[NBIND];   // Switch button (HidNpadButton_*) for A, B, X, Y, L, R, Start, Select, Item box
} PortSettings;

extern PortSettings g_set;
extern int g_menu_open;
extern int g_ptr_view;      // single-screen mode: the pointer is up (right stick), so the bottom screen is shown
extern int g_map_view;      // single-screen mode: the game's pause menu frame is on the bottom screen (main_nx.c), so that is shown
extern int g_auto_bottom;   // single-screen mode: the bottom screen shown by itself (the file select screen is up)   // single-screen mode (top screen only): the bottom screen shown instead, a minus tap toggles it

void port_menu_init(const char* settings_path);
// Feeds the Switch buttons (held) each frame. Returns the 3DS button bits for the game (0 while
// the menu is open), handling the hold-minus gesture.
u32 port_menu_input(u64 held);
u32 port_menu_player_two_actions(u64 held);
int port_menu_player_two_reserve(u64 held, int active);
// The menu panel, PANEL_W x PANEL_H RGBA with alpha (straight), when it changed since the last call
// (else 0): the quick menu's window, drawn blended in the middle of the dimmed output.
#define PANEL_W 640
#define PANEL_H 704
const u32* port_menu_panel(void);
// Where the screens go on the 1280x720 output for the current layout (w or h 0: not shown).
typedef struct { int x, y, w, h; } Rect;
void port_menu_layout(Rect* top, Rect* bottom);
// The frame counter, FPS_W x FPS_H RGBA with alpha, redrawn when the value changes (else 0). fps10 is tenths.
#define FPS_W 128
#define FPS_H 28
const u32* port_menu_fps(int fps10);
int port_menu_beam_request(void);       // Player one requested the item box
void port_menu_clocks_refresh(void);   // every few seconds: the chosen clocks again if the system changed them
void port_menu_clocks_restore(void);
int port_menu_scale_halves(void);
void port_menu_cheats_apply(void);     // every refresh: the cheats that write the game's player record      // the chosen 3D screen resolution, in halves (2 = 1x ... 6 = 3x)   // at exit: the system's clocks
