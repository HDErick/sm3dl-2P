// Native Windows display, controller, touchscreen and audio for the shared PC runtime.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <xinput.h>
#include <stdio.h>
#include "msr_cpu.h"
#include "msr_log.h"
#include "audio_stretch.h"
#include "bottom_screen.h"
#include "pica.h"
#include "player_picker.h"

extern u32 msr_buttons;
extern s16 msr_circle_x, msr_circle_y, msr_accel[3];
extern s16 msr_luigi_circle_x, msr_luigi_circle_y;
int msr_coop_telescope_player_two(void);
void msr_coop_set_second_pad_buttons(u32 buttons);
extern int msr_touch_down;
extern u16 msr_touch_x, msr_touch_y;
extern void (*msr_hid_poll_hook)(void);
extern void (*msr_vblank_wait_hook)(void);
extern void (*msr_lcd_hook)(int, u32, u32, u32);
extern volatile int sched_pause_request, sched_parked;
extern volatile unsigned msr_scene_changes;
void sched_shutdown(void);
void pica_raster_stop(void);
void msr_vk_finish_scanout(void);
int msr_coop_fast_boot(void);
int msr_coop_boot_pending(void);
void msr_coop_top_frame(const u32* bgrx, int screen);
void msr_coop_set_revive_a(unsigned held);
void msr_request_reserve(unsigned player);
int msr_coop_has_players(void);
int msr_coop_credits_steering(void);
void msr_coop_note_world_map(const u32* pixels);

enum { LCD_HEIGHT = 240, TOP_WIDTH = 400, BOTTOM_WIDTH = 320 };
static HWND window;
static SRWLOCK lcd_lock = SRWLOCK_INIT;
static u32 lcd_pixels[2][TOP_WIDTH * LCD_HEIGHT];
static const int lcd_widths[] = {TOP_WIDTH, BOTTOM_WIDTH};
static int stacked, manual_touch, menu_visible, pause_visible, bottom_kind;
static int boot_display;
static LONGLONG qpc_hz, next_vblank;
static HANDLE pace_timer;
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// Sleep on a high-resolution timer, then spin the last millisecond. Plain Sleep can wake a whole
// 15.6 ms timer tick late when Windows does not honor timeBeginPeriod.
static void wait_until(LONGLONG deadline) {
    const LONGLONG spin = qpc_hz / 1000;
    for (;;) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONGLONG left = deadline - now.QuadPart;
        if (left <= 0) return;
        if (left <= spin) { YieldProcessor(); continue; }
        LARGE_INTEGER due = {.QuadPart = -((left - spin) * 10000000 / qpc_hz)};
        if (pace_timer && SetWaitableTimer(pace_timer, &due, 0, NULL, NULL, FALSE))
            WaitForSingleObject(pace_timer, INFINITE);
        else Sleep(left - spin > qpc_hz / 500 ? 1 : 0);
    }
}

// Keep the probe's guest timers deterministic and pace their VBlanks against Windows time.
// The game renders at 30 fps and does a frame's work inside one of the two VBlank periods, so a
// late VBlank is normal: the next one comes at once and the average stays at 59.83 Hz.
// Only a real hitch (loading) lets go of the lost time, so the game never runs ahead to catch up.
static void pace_vblank(void) {
    // Finish the queued LCD transfer before sleeping so GPU work counts toward this frame's budget.
    msr_vk_finish_scanout();
    if (msr_coop_fast_boot()) return;
    // MSR_UNPACED=1 runs as fast as the host allows, for measuring speed headroom.
    static int unpaced = -1;
    if (unpaced < 0) unpaced = getenv("MSR_UNPACED") != NULL;
    if (unpaced) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const LONGLONG period = qpc_hz * 16715 / 1000000, max_behind = period * 8;
    static unsigned frames, resets;
    static LONGLONG behind_max, dropped;
    if (next_vblank && now.QuadPart - next_vblank > behind_max) behind_max = now.QuadPart - next_vblank;
    if (!next_vblank || now.QuadPart - next_vblank > max_behind) {
        if (next_vblank) { resets++; dropped += now.QuadPart - next_vblank; }
        next_vblank = now.QuadPart;
    }
    wait_until(next_vblank);
    next_vblank += period;
    if (++frames == 600) {
        double ms = 1000.0 / qpc_hz;
        msr_receipt("pacing: most behind %.1f ms, %u hitches dropped %.1f ms", behind_max * ms, resets, dropped * ms);
        frames = resets = 0;
        behind_max = dropped = 0;
    }
}

// The caller holds lcd_lock so the paint and touch coordinates use the same layout.
static void display_rects(HWND hwnd, RECT lcd[2], int picker_visible) {
    RECT client;
    GetClientRect(hwnd, &client);
    int width = client.right, height = client.bottom;
    int rows = stacked ? 2 : 1;
    int visible = menu_visible || pause_visible || manual_touch || picker_visible;
    int aspect_width = stacked ? TOP_WIDTH : lcd_widths[visible];
    if (width * rows * LCD_HEIGHT > height * aspect_width)
        width = height * aspect_width / (rows * LCD_HEIGHT);
    height = width * LCD_HEIGHT / aspect_width;
    for (int screen = 0; screen < 2; screen++) {
        SetRectEmpty(&lcd[screen]);
        if (!stacked && screen != visible) continue;
        int w = width * lcd_widths[screen] / aspect_width;
        int x = (client.right - w) / 2;
        int y = (client.bottom - height * rows) / 2 + (stacked ? screen * height : 0);
        SetRect(&lcd[screen], x, y, x + w, y + height);
    }
}

static void update_bottom_view(void) {
    static unsigned scene_seen;
    static int menu_count, pause_count, files_rule;
    const BottomScreen screen = {lcd_pixels[1], BOTTOM_WIDTH, 1};
    bottom_kind = msr_bottom_kind(&screen, &files_rule);
    int menu = bottom_kind == BK_FILES || bottom_kind == BK_INFO || bottom_kind == BK_DIALOG;
    if (menu) menu_count = 30;
    else if (bottom_kind == BK_HUD || scene_seen != msr_scene_changes) menu_count = 0;
    else if (menu_count) menu_count--;
    scene_seen = msr_scene_changes;
    if (bottom_kind == BK_PAUSE) pause_count = 3;
    else if (pause_count) pause_count--;
    menu_visible = menu_count != 0;
    pause_visible = pause_count != 0;
}

enum { WM_APP_FPS = WM_APP + 1 };

// Count the game's new top-screen pictures (it alternates two framebuffers) for the title bar.
static void count_frame(u32 address) {
    static u32 last_address;
    static unsigned pictures;
    static LONGLONG since;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (address != last_address) { last_address = address; pictures++; }
    if (!since) since = now.QuadPart;
    if (qpc_hz && now.QuadPart - since >= qpc_hz) {
        PostMessageW(window, WM_APP_FPS, (WPARAM)((pictures * qpc_hz + (now.QuadPart - since) / 2) / (now.QuadPart - since)), 0);
        pictures = 0;
        since = now.QuadPart;
    }
}

static void show_lcd(int screen, u32 address, u32 stride, u32 format) {
    // Fast-forward still scans out the clear color on frames where the game skipped its draws.
    // Keep those frames out of GDI and switch only after normal rendering has resumed.
    if (msr_coop_boot_pending()) {
        if (screen == 0 && getenv("MSR_COOP_SHOT")) {
            // Test shots (the world map) still come from the frames the game draws while it is fast
            // forwarded; the skipped ones scan out the clear color alone.
            static u32 boot_top[TOP_WIDTH * LCD_HEIGHT];
            if (pica_copy_screen_bgrx(boot_top, 0, address, stride, format) &&
                (boot_top[0] != boot_top[TOP_WIDTH * 120 + 200] || boot_top[0] != boot_top[TOP_WIDTH * 200 + 100]))
                msr_coop_top_frame(boot_top, 0);
        }
        if (screen == 1) {
            AcquireSRWLockExclusive(&lcd_lock);
            if (pica_copy_screen_bgrx(lcd_pixels[1], 1, address, stride, format))
                msr_coop_note_world_map(lcd_pixels[1]);
            ReleaseSRWLockExclusive(&lcd_lock);
        }
        return;
    }
    if (screen == 0) count_frame(address);
    static unsigned boot_frames;
    AcquireSRWLockExclusive(&lcd_lock);
    int copied = pica_copy_screen_bgrx(lcd_pixels[screen], screen, address, stride, format);
    if (copied && screen == 1) update_bottom_view();
    if (copied) msr_coop_top_frame(lcd_pixels[screen], screen);
    if (boot_display && copied) {
        if (screen == 0) boot_frames++;
        if (bottom_kind == BK_HUD || menu_visible || pause_visible || boot_frames >= 120) boot_display = 0;
    }
    int show = copied && !boot_display;
    ReleaseSRWLockExclusive(&lcd_lock);
    if (show) InvalidateRect(window, NULL, FALSE);
}

// The window thread paints from its own copy, so a slow GDI stretch to a large window never holds
// lcd_lock while the game thread waits to hand over the next frame.
static u32 paint_pixels[2][TOP_WIDTH * LCD_HEIGHT];

static void draw_lcd(HDC dc, const RECT* dest, int screen, int x, int y, int width, int height) {
    if (IsRectEmpty(dest)) return;
    int stride = lcd_widths[screen];
    const BITMAPINFO info = {.bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER), .biWidth = stride, .biHeight = -height,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
    }};
    StretchDIBits(dc, dest->left, dest->top, dest->right - dest->left, dest->bottom - dest->top,
                  x, 0, width, height, paint_pixels[screen] + y * stride, &info, DIB_RGB_COLORS, SRCCOPY);
}

static void draw_course_hud(HDC dc, const RECT* top) {
    int scale = top->right - top->left;
    int bar_width = scale * 2 / 5;
    int bar_height = bar_width * 35 / BOTTOM_WIDTH;
    int x = top->left + (scale - bar_width) / 2, y = top->top + scale / 200;
    RECT bar = {x, y, x + bar_width, y + bar_height};
    draw_lcd(dc, &bar, 1, 0, 0, BOTTOM_WIDTH, 35);

    int size = scale / 10;
    x = top->right - size - scale / 100;
    y = top->top + scale * 7 / 100;
    RECT item = {x, y, x + size, y + size};
    int saved = SaveDC(dc);
    HRGN clip = CreateEllipticRgn(item.left, item.top, item.right, item.bottom);
    if (saved && clip) {
        ExtSelectClipRgn(dc, clip, RGN_AND);
        draw_lcd(dc, &item, 1, 86, 54, 148, 148);
    }
    if (clip) DeleteObject(clip);
    if (saved) RestoreDC(dc, saved);
}

static void draw_client(HWND hwnd, HDC dc) {
    RECT client;
    GetClientRect(hwnd, &client);
    RECT lcd[2];
    AcquireSRWLockShared(&lcd_lock);
    int loading = boot_display, course_hud = !stacked && bottom_kind == BK_HUD;
    u32 picker = msr_player_picker_frame();
    if (!loading) {
        display_rects(hwnd, lcd, picker != 0);
        for (int i = 0; i < 2; i++)
            if (!IsRectEmpty(&lcd[i]) || (i == 1 && course_hud)) memcpy(paint_pixels[i], lcd_pixels[i], sizeof paint_pixels[i]);
    }
    ReleaseSRWLockShared(&lcd_lock);
    FillRect(dc, &client, GetStockObject(BLACK_BRUSH));
    SetStretchBltMode(dc, COLORONCOLOR);
    if (loading) {
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(230, 230, 230));
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        DrawTextW(dc, L"Loading World 1-1…", -1, &client, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (picker) msr_player_picker_draw(paint_pixels[1], picker, 0);
    for (int i = 0; i < 2; i++) draw_lcd(dc, &lcd[i], i, 0, 0, lcd_widths[i], LCD_HEIGHT);
    if (course_hud && !IsRectEmpty(&lcd[0])) draw_course_hud(dc, &lcd[0]);
}

// Compose the letterbox, LCDs and HUD offscreen. Publishing them in one
// BitBlt keeps the compositor from seeing a black client area between GDI calls.
static HDC back_dc;
static HBITMAP back_bitmap;
static int back_width, back_height;

static void paint_window(HWND hwnd, HDC target) {
    RECT client;
    GetClientRect(hwnd, &client);
    int width = client.right, height = client.bottom;
    if (width <= 0 || height <= 0) return;
    if (!back_dc) back_dc = CreateCompatibleDC(target);
    if (!back_dc) return;
    if (width != back_width || height != back_height) {
        HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
        if (!bitmap) return;
        HGDIOBJ previous = SelectObject(back_dc, bitmap);
        if (!previous || previous == HGDI_ERROR) {
            DeleteObject(bitmap);
            return;
        }
        if (back_bitmap) DeleteObject(back_bitmap);
        back_bitmap = bitmap;
        back_width = width;
        back_height = height;
    }
    draw_client(hwnd, back_dc);
    BitBlt(target, 0, 0, width, height, back_dc, 0, 0, SRCCOPY);
}

static int key_down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

static void set_manual_touch(int active) {
    AcquireSRWLockExclusive(&lcd_lock);
    int changed = manual_touch != active;
    manual_touch = active;
    ReleaseSRWLockExclusive(&lcd_lock);
    if (changed) InvalidateRect(window, NULL, FALSE);
}

static void poll_input(void) {
    static const int keys[] = {'K', VK_SPACE, VK_BACK, VK_RETURN, VK_RIGHT, VK_LEFT, VK_UP, VK_DOWN,
                               'E', 'Q', 'I', VK_SHIFT};
    static const WORD pad_buttons[] = {
        XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START,
        XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_UP,
        XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_X,
    };
    msr_buttons = 0;
    msr_circle_x = msr_circle_y = 0;
    msr_luigi_circle_x = msr_luigi_circle_y = 0;
    msr_touch_down = 0;
    static unsigned reserve_held;
    if (GetForegroundWindow() != window) {
        reserve_held = 0;
        msr_coop_set_revive_a(0);
        msr_coop_set_second_pad_buttons(0);
        set_manual_touch(0);
        return;
    }

    int credits_steering = msr_coop_credits_steering();
    int coop = msr_coop_has_players() || credits_steering;
    XINPUT_STATE pads[2] = {0};
    unsigned connected = 0;
    for (DWORD i = 0; i < XUSER_MAX_COUNT && connected < (coop ? 2u : 1u); i++) {
        XINPUT_STATE state;
        if (XInputGetState(i, &state) == ERROR_SUCCESS) pads[connected++] = state;
    }
    XINPUT_STATE pad = pads[0];
    unsigned reserve = (pad.Gamepad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 1u : 0u) |
                       (pads[1].Gamepad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 2u : 0u);
    unsigned reserve_pressed = reserve & ~reserve_held;
    reserve_held = reserve;
    if (reserve_pressed && bottom_kind == BK_HUD && !msr_player_picker_selection())
        msr_request_reserve((reserve_pressed & 1u) ? 1u : 2u);
    set_manual_touch(key_down(VK_TAB) || (pad.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB));
    u32 second_buttons = 0;
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        int shared_key = !(coop && i >= 4 && i <= 7) && key_down(keys[i]);
        if (shared_key || (pad.Gamepad.wButtons & pad_buttons[i])) msr_buttons |= 1u << i;
        if (shared_key || (pads[1].Gamepad.wButtons & pad_buttons[i])) second_buttons |= 1u << i;
    }
    if (key_down(VK_RCONTROL)) second_buttons |= 1u;
    msr_coop_set_second_pad_buttons(coop ? second_buttons : 0);
    if (msr_player_picker_selection()) {
        if (key_down(VK_RETURN)) msr_buttons |= 1u;
        if (key_down(VK_ESCAPE)) msr_buttons |= 2u;
    }
    unsigned revive = msr_buttons & 1u;
    if (coop && (key_down(VK_RCONTROL) || (pads[1].Gamepad.wButtons & pad_buttons[0]))) revive |= 2u;
    msr_coop_set_revive_a(revive);

    if (coop) {
        int x = key_down(VK_RIGHT) - key_down(VK_LEFT);
        int y = key_down(VK_UP) - key_down(VK_DOWN);
        int length = x && y ? 110 : 156;
        msr_luigi_circle_x = (s16)(x * length);
        msr_luigi_circle_y = (s16)(y * length);
        if ((credits_steering || msr_coop_telescope_player_two()) && !x && !y) {
            x = pads[1].Gamepad.sThumbLX;
            y = pads[1].Gamepad.sThumbLY;
            if ((s64)x * x + (s64)y * y > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) {
                msr_luigi_circle_x = (s16)(x * 156 / 32768);
                msr_luigi_circle_y = (s16)(y * 156 / 32768);
            }
        }
    }

    int x = key_down('D') - key_down('A'), y = key_down('W') - key_down('S');
    if (x || y) {
        int length = x && y ? 110 : 156;
        msr_circle_x = (s16)(x * length);
        msr_circle_y = (s16)(y * length);
    } else {
        x = pad.Gamepad.sThumbLX;
        y = pad.Gamepad.sThumbLY;
        if ((s64)x * x + (s64)y * y > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE * XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) {
            msr_circle_x = (s16)(x * 156 / 32768);
            msr_circle_y = (s16)(y * 156 / 32768);
        }
    }

    POINT point;
    if (!key_down(VK_LBUTTON) || !GetCursorPos(&point) || !ScreenToClient(window, &point)) return;
    RECT lcd[2];
    AcquireSRWLockShared(&lcd_lock);
    display_rects(window, lcd, msr_player_picker_selection() != 0);
    ReleaseSRWLockShared(&lcd_lock);
    const RECT* touch = &lcd[1];
    if (!PtInRect(touch, point)) return;
    msr_touch_x = (u16)((point.x - touch->left) * BOTTOM_WIDTH / (touch->right - touch->left));
    msr_touch_y = (u16)((point.y - touch->top) * LCD_HEIGHT / (touch->bottom - touch->top));
    msr_touch_down = 1;
}

enum { AUDIO_RATE = 48000, AUDIO_FRAMES = 960, AUDIO_BUFFERS = 3, AUDIO_RING = 65536 };
extern s16 msr_audio_ring[];
extern volatile u32 msr_audio_write;
static HWAVEOUT audio;
static WAVEHDR packets[AUDIO_BUFFERS];
static s16 samples[AUDIO_BUFFERS][AUDIO_FRAMES * 2];

static void close_audio(void) {
    if (!audio) return;
    waveOutReset(audio);
    for (unsigned i = 0; i < AUDIO_BUFFERS; i++)
        if (packets[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(audio, &packets[i], sizeof(WAVEHDR));
    waveOutClose(audio);
    audio = NULL;
}

static void open_audio(void) {
    stretch_reset();
    WAVEFORMATEX format = {
        .wFormatTag = WAVE_FORMAT_PCM, .nChannels = 2, .nSamplesPerSec = AUDIO_RATE,
        .nAvgBytesPerSec = AUDIO_RATE * 4, .nBlockAlign = 4, .wBitsPerSample = 16,
    };
    if (waveOutOpen(&audio, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        audio = NULL;
        fputs("Windows audio output could not be opened.\n", stderr);
        return;
    }
    for (unsigned i = 0; i < AUDIO_BUFFERS; i++) {
        packets[i].lpData = (char*)samples[i];
        packets[i].dwBufferLength = sizeof samples[i];
        if (waveOutPrepareHeader(audio, &packets[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            close_audio();
            return;
        }
    }
}

static void fill_audio(void) {
    if (!audio || !msr_audio_write) return;
    for (unsigned i = 0; i < AUDIO_BUFFERS; i++) {
        if (packets[i].dwFlags & WHDR_INQUEUE) continue;
        stretch_fill(samples[i], AUDIO_FRAMES, AUDIO_RATE, msr_audio_ring, AUDIO_RING, msr_audio_write);
        if (waveOutWrite(audio, &packets[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            close_audio();
            return;
        }
    }
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_window(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: paint_window(hwnd, (HDC)wparam); return 0;
    case WM_SIZE: InvalidateRect(hwnd, NULL, FALSE); return 0;
    case WM_KEYDOWN:
        if (wparam == VK_F2 && !(lparam & (1L << 30))) {
            AcquireSRWLockExclusive(&lcd_lock);
            stacked = !stacked;
            ReleaseSRWLockExclusive(&lcd_lock);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    case WM_TIMER: fill_audio(); return 0;
    case WM_APP_FPS: {
        wchar_t title[64];
        swprintf(title, 64, L"SM3DL-nx | Windows | %u fps", (unsigned)wparam);
        SetWindowTextW(hwnd, title);
        return 0;
    }
    case WM_CLOSE: PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

typedef struct {
    const char *data, *output;
    int (*run)(const char*, const char*, int);
} Game;

static DWORD WINAPI game_thread(void* ptr) {
    const Game* game = ptr;
    return (DWORD)game->run(game->data, game->output, 1);
}

int msr_win_run(const char* data, const char* output, int (*run)(const char*, const char*, int)) {
    SetProcessDPIAware();
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = instance,
                     .hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)), .lpszClassName = L"SM3DL"};
    if (!RegisterClassW(&cls)) return 1;
    RECT size = {0, 0, TOP_WIDTH * 2, LCD_HEIGHT * 2};
    AdjustWindowRect(&size, WS_OVERLAPPEDWINDOW, FALSE);
    window = CreateWindowW(cls.lpszClassName, L"SM3DL-nx | Windows", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, size.right - size.left, size.bottom - size.top,
                           NULL, NULL, instance, NULL);
    if (!window) return 1;
    // The scheduler waits for events inside a 16.7 ms VBlank period.
    int precise_timer = timeBeginPeriod(1) == TIMERR_NOERROR;
    LARGE_INTEGER frequency;
    if (QueryPerformanceFrequency(&frequency)) {
        qpc_hz = frequency.QuadPart;
        msr_vblank_wait_hook = pace_vblank;
        pace_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!pace_timer) pace_timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    }
    open_audio();
    if (audio) SetTimer(window, 1, 10, NULL);
    msr_accel[1] = 512;
    msr_player_picker_enable();
    msr_hid_poll_hook = poll_input;
    msr_lcd_hook = show_lcd;
    boot_display = msr_coop_boot_pending();
    ShowWindow(window, SW_SHOW);

    Game game = {data, output, run};
    HANDLE worker = CreateThread(NULL, 32u << 20, game_thread, &game, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    DWORD result = 1;
    int stopped = worker == NULL;
    if (worker) {
        int closing = 0;
        while (!closing && MsgWaitForMultipleObjects(1, &worker, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { closing = 1; break; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (closing) {
            sched_pause_request = 1;
            for (int i = 0; i < 200 && !sched_parked && WaitForSingleObject(worker, 10) == WAIT_TIMEOUT; i++) {}
            if (sched_parked) {
                sched_shutdown();
                WaitForSingleObject(worker, INFINITE);
                void msr_vk_report(void);
                msr_vk_report();
                msr_receipt("Windows: game threads stopped");
                msr_log_close();
            }
            result = 0;
        } else GetExitCodeThread(worker, &result);
        stopped = WaitForSingleObject(worker, 0) == WAIT_OBJECT_0;
        CloseHandle(worker);
    } else fprintf(stderr, "Could not start the Windows game thread (%lu).\n", (unsigned long)GetLastError());
    close_audio();
    if (stopped) {
        void msr_vk_stop(void);
        msr_vk_stop();
        pica_raster_stop();
    }
    if (pace_timer) CloseHandle(pace_timer);
    if (precise_timer) timeEndPeriod(1);
    DestroyWindow(window);
    if (back_dc) DeleteDC(back_dc);
    if (back_bitmap) DeleteObject(back_bitmap);
    return (int)result;
}
