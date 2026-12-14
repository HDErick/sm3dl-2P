// Same post-file-selection menu on Windows and Switch.
#include <stdatomic.h>
#include "player_picker.h"
#include "player_picker_art.h"
#include "msr_log.h"

enum {
    ACCEPT = 1u, BACK = 2u, NEXT = 0x10u | 0x80u, PREVIOUS = 0x20u | 0x40u,
    TOUCH = 0x1000u, ACTIONS = ACCEPT | BACK | TOUCH,
    FILE_SLOT = 0x3C, FILE_APPEAR = 0x3F18EC,
    SELECTION_MASK = 3u, WIPE_WHITE = 4u, BRIGHTNESS_SHIFT = 8, FULL_BRIGHTNESS = 255,
};

void F_00280608(Cpu* cpu);
int msr_coop_default_player_count(void);
void msr_coop_choose_player_count(int count);
unsigned msr_bottom_swaps(void);

// Publish focus and fade together for the host presentation thread.
static atomic_uint visual;
static int enabled, reply, armed, wait_release;
static int loading, covered;
static unsigned previous;
static unsigned covered_swap;
static u32 wipe_actors[2];

static void set_frame(int count, unsigned brightness, int white) {
    u32 frame = count | (brightness << BRIGHTNESS_SHIFT) | (white ? WIPE_WHITE : 0);
    atomic_store_explicit(&visual, frame, memory_order_relaxed);
}

#ifdef __SWITCH__
enum { CONTROLLERS_IDLE, CONTROLLERS_REQUESTED, CONTROLLERS_OPEN,
       CONTROLLERS_CONFIRMED, CONTROLLERS_CANCELED };
static atomic_int controller_setup;
static atomic_int player_count = 1;

// The picker runs on the guest thread. The Switch main loop owns the system applet.
int msr_player_picker_take_controller_request(void) {
    int requested = CONTROLLERS_REQUESTED;
    return atomic_compare_exchange_strong(&controller_setup, &requested, CONTROLLERS_OPEN);
}

void msr_player_picker_finish_controller_setup(int confirmed) {
    atomic_store(&controller_setup, confirmed ? CONTROLLERS_CONFIRMED : CONTROLLERS_CANCELED);
}

int msr_player_picker_players(void) {
    return atomic_load_explicit(&player_count, memory_order_relaxed);
}
#endif

static void accept_count(int count) {
    set_frame(count, FULL_BRIGHTNESS, 0);
#ifdef __SWITCH__
    if (count == 2) {
        atomic_store(&controller_setup, CONTROLLERS_REQUESTED);
        return;
    }
#endif
    reply = count;
}

void msr_player_picker_enable(void) {
    enabled = 1;
}

u32 msr_player_picker_frame(void) {
    return atomic_load_explicit(&visual, memory_order_relaxed);
}

int msr_player_picker_selection(void) {
    return msr_player_picker_frame() & SELECTION_MASK;
}

void msr_player_picker_set_wipe(u32 actor, int white) {
    wipe_actors[white] = actor;
}

void msr_player_picker_update_wipe(u32 actor, int finished) {
    if (!loading || covered || (actor != wipe_actors[0] && actor != wipe_actors[1])) return;
    int white = actor == wipe_actors[1];
    if (finished) {
        covered = 1;
        covered_swap = msr_bottom_swaps();
        set_frame(reply, 0, white);
        return;
    }
    // Read the same Appear animation frame and length as the native wipe's end check.
    u32 controller = rd32(rd32(actor + 0x18u) + 0x14u);
    u32 animation = rd32(controller + 0x18u);
    unsigned length = rd16(rd32(animation + 0xCu) + 8u);
    u32 frame_bits = rd32(controller + 0xCu);
    float frame;
    memcpy(&frame, &frame_bits, sizeof frame);
    if (!length || !(frame >= 0.0f && frame <= (float)length)) return;
    float t = frame / (float)length;
    float opacity = t * t * (3.0f - 2.0f * t);
    set_frame(reply, (unsigned)((1.0f - opacity) * FULL_BRIGHTNESS + 0.5f), white);
}

int msr_player_picker_confirm(Cpu* cpu, u32 file_menu) {
    if (!enabled) return 1;
    if (loading) return 0;
    unsigned slot = rd32(file_menu + FILE_SLOT);
    if (slot >= 3) return 1;
    if (!msr_player_picker_selection()) {
        int count = msr_coop_default_player_count();
        if (!count) return 1;
        reply = armed = 0;
        previous = 0;
        set_frame(count, FULL_BRIGHTNESS, 0);
        msr_receipt("Player picker: choose players for file %c", 'A' + (int)slot);
        return 0;
    }
    if (!reply) return 0;
    wait_release = 1;
    if (reply < 0) {
        set_frame(0, 0, 0);
        wr32(file_menu + FILE_SLOT, ~0u);
        Cpu guest = *cpu;
        guest.r[13] = (guest.r[13] - 0x200u) & ~7u;
        guest.r[0] = file_menu;
        guest.r[1] = FILE_APPEAR;
        guest.r[14] = 0;
        F_00280608(&guest);
        msr_receipt("Player picker: player choice canceled for file %c", 'A' + (int)slot);
        return 0;
    }
    loading = 1;
    covered = 0;
    msr_coop_choose_player_count(reply);
#ifdef __SWITCH__
    atomic_store_explicit(&player_count, reply, memory_order_relaxed);
#endif
    msr_receipt("Player picker: file %c selected for %d player%s", 'A' + (int)slot,
                reply, reply == 2 ? "s" : "");
    return 1;
}

int msr_player_picker_poll(u32 buttons, s16 x, s16 y, int touch, u16 tx, u16 ty) {
    if (loading) {
        // The native covered frame must be on the bottom screen before we reveal it.
        if (!covered || msr_bottom_swaps() == covered_swap) return 1;
        loading = 0;
        set_frame(0, 0, 0);
    }
    int count = msr_player_picker_selection();
    if (!count && !wait_release) return 0;
    unsigned held = buttons & (ACCEPT | BACK | NEXT | PREVIOUS);
    if (x < -75 || y > 75) held |= 0x20u;
    if (x > 75 || y < -75) held |= 0x10u;
    if (touch) held |= TOUCH;

    if (!count) {
        wait_release = (held & ACTIONS) != 0;
        return 1;
    }
    unsigned pressed = held & ~previous;
    previous = held;
#ifdef __SWITCH__
    int setup = atomic_load(&controller_setup);
    if (setup != CONTROLLERS_IDLE) {
        if (setup == CONTROLLERS_CONFIRMED) reply = 2;
        if (setup == CONTROLLERS_CANCELED) armed = 0;
        if (setup == CONTROLLERS_CONFIRMED || setup == CONTROLLERS_CANCELED)
            atomic_store(&controller_setup, CONTROLLERS_IDLE);
        return 1;
    }
#endif
    if (!armed) {
        armed = !(held & ACTIONS);
        return 1;
    }
    if (reply) return 1;
    if (pressed & BACK) {
        reply = -1;
        return 1;
    }
    if (pressed & PREVIOUS) count = 1;
    else if (pressed & NEXT) count = 2;
    set_frame(count, FULL_BRIGHTNESS, 0);
    if (pressed & ACCEPT) {
        accept_count(count);
    } else if ((pressed & TOUCH) && tx >= PICKER_BUTTON_X &&
               tx < PICKER_BUTTON_X + PICKER_BUTTON_W) {
        for (int i = 0; i < 2; i++)
            if (ty >= picker_button_y[i] && ty < picker_button_y[i] + PICKER_BUTTON_H)
                accept_count(i + 1);
    }
    return 1;
}

static u32 picker_pixel(u16 color, unsigned brightness, unsigned white, int switch_upload) {
    unsigned r = (color >> 11) & 31, g = (color >> 5) & 63, b = color & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    r = (r * brightness + white) / FULL_BRIGHTNESS;
    g = (g * brightness + white) / FULL_BRIGHTNESS;
    b = (b * brightness + white) / FULL_BRIGHTNESS;
    return switch_upload ? (0xff000000u | (b << 16) | (g << 8) | r) : ((r << 16) | (g << 8) | b);
}

void msr_player_picker_draw(u32* pixels, u32 frame, int switch_upload) {
    int selection = frame & SELECTION_MASK;
    unsigned brightness = frame >> BRIGHTNESS_SHIFT;
    unsigned white = (frame & WIPE_WHITE) ? FULL_BRIGHTNESS * (FULL_BRIGHTNESS - brightness) : 0;
    const int width = MSR_PICKER_WIDTH, height = MSR_PICKER_HEIGHT;
    for (int y = 0; y < height; y++) {
        u32* line = pixels + (switch_upload ? height - 1 - y : y) * width;
        for (int x = 0; x < width; x++) line[x] = picker_pixel(picker_art[y][x], brightness, white, switch_upload);
    }
    // The file list indicates focus with a pair of dark corners at each end of the row.
    u32 color = picker_pixel(0x8800u, brightness, white, switch_upload);
    int top = picker_button_y[selection - 1] + 7;
    int bottom = picker_button_y[selection - 1] + PICKER_BUTTON_H - 12;
    int left = PICKER_BUTTON_X + 13, right = PICKER_BUTTON_X + PICKER_BUTTON_W - 14;
    for (int y = 0; y < 8; y++) {
        int ty = switch_upload ? height - 1 - (top + y) : top + y;
        int by = switch_upload ? height - 1 - (bottom - y) : bottom - y;
        for (int x = 0; x < (y < 3 ? 8 : 3); x++) {
            pixels[ty * width + left + x] = pixels[by * width + left + x] = color;
            pixels[ty * width + right - x] = pixels[by * width + right - x] = color;
        }
    }
}
