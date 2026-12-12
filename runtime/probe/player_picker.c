// Same post-file-selection menu on Windows and Switch.
#include <stdatomic.h>
#include "player_picker.h"
#include "player_picker_art.h"
#include "msr_log.h"

enum {
    ACCEPT = 1u, BACK = 2u, NEXT = 0x10u | 0x80u, PREVIOUS = 0x20u | 0x40u,
    TOUCH = 0x1000u, ACTIONS = ACCEPT | BACK | TOUCH,
    FILE_SLOT = 0x3C, FILE_APPEAR = 0x3F18EC,
};

void F_00280608(Cpu* cpu);
int msr_coop_default_player_count(void);
void msr_coop_choose_player_count(int count);

static atomic_int selection;
static int enabled, reply, armed, wait_release;
static unsigned previous;

void msr_player_picker_enable(void) {
    enabled = 1;
}

int msr_player_picker_selection(void) {
    return atomic_load_explicit(&selection, memory_order_relaxed);
}

int msr_player_picker_confirm(Cpu* cpu, u32 file_menu) {
    if (!enabled) return 1;
    unsigned slot = rd32(file_menu + FILE_SLOT);
    if (slot >= 3) return 1;
    if (!msr_player_picker_selection()) {
        int count = msr_coop_default_player_count();
        if (!count) return 1;
        reply = armed = 0;
        previous = 0;
        atomic_store_explicit(&selection, count, memory_order_relaxed);
        msr_receipt("Player picker: choose players for file %c", 'A' + (int)slot);
        return 0;
    }
    if (!reply) return 0;
    atomic_store_explicit(&selection, 0, memory_order_relaxed);
    wait_release = 1;
    if (reply < 0) {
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
    msr_coop_choose_player_count(reply);
    msr_receipt("Player picker: file %c selected for %d player%s", 'A' + (int)slot,
                reply, reply == 2 ? "s" : "");
    return 1;
}

int msr_player_picker_poll(u32 buttons, s16 x, s16 y, int touch, u16 tx, u16 ty) {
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
    atomic_store_explicit(&selection, count, memory_order_relaxed);
    if (pressed & ACCEPT) {
        reply = count;
    } else if ((pressed & TOUCH) && tx >= PICKER_BUTTON_X &&
               tx < PICKER_BUTTON_X + PICKER_BUTTON_W) {
        for (int i = 0; i < 2; i++)
            if (ty >= picker_button_y[i] && ty < picker_button_y[i] + PICKER_BUTTON_H)
                reply = i + 1;
    }
    return 1;
}

static u32 picker_pixel(u16 color, int switch_upload) {
    unsigned r = (color >> 11) & 31, g = (color >> 5) & 63, b = color & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return switch_upload ? (0xff000000u | (b << 16) | (g << 8) | r) : ((r << 16) | (g << 8) | b);
}

void msr_player_picker_draw(u32* pixels, int selection, int switch_upload) {
    const int width = MSR_PICKER_WIDTH, height = MSR_PICKER_HEIGHT;
    for (int y = 0; y < height; y++) {
        u32* line = pixels + (switch_upload ? height - 1 - y : y) * width;
        for (int x = 0; x < width; x++) line[x] = picker_pixel(picker_art[y][x], switch_upload);
    }
    // The file list indicates focus with a pair of dark corners at each end of the row.
    u32 color = picker_pixel(0x8800u, switch_upload);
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
