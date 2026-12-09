#pragma once
#include <stdlib.h>
#include "msr_cpu.h"

typedef struct {
    const u32* top;
    int stride;   // pixels per row, negative for a bottom-up image
    int bgr;
} BottomScreen;

static inline u32 bottom_pixel(const BottomScreen* screen, int x, int y) {
    u32 color = screen->top[y * screen->stride + x];
    if (screen->bgr) color = ((color >> 16) & 255) | (color & 0x00ff00) | ((color & 255) << 16);
    return color;
}

// Single-screen mode: what the game's bottom screen shows, from its last picture (rows from the top).
// Checked against 4000 bottom-screen pictures of probe runs and the console's (tools: the scratch
// det.py): the course HUD (green bar over a light background), the pause menu (yellow, the course
// name's dark outline in the bar), the file select (light, the files' yellow buttons) and the
// system-style dialogs (a light grey box over a darkened screen: Welcome, file created, StreetPass,
// Mii notice, Return to course selection?).
enum { BK_NONE, BK_HUD, BK_PAUSE, BK_FILES, BK_DIALOG, BK_INFO };   // BK_INFO: a file's own screen (Copy, Erase)
#define PR(c) ((int)((c) & 0xFF))
#define PG(c) ((int)(((c) >> 8) & 0xFF))
#define PB(c) ((int)(((c) >> 16) & 0xFF))
static inline int c_max(u32 c) { int m = PR(c); if (PG(c) > m) m = PG(c); if (PB(c) > m) m = PB(c); return m; }
static inline int c_min(u32 c) { int m = PR(c); if (PG(c) < m) m = PG(c); if (PB(c) < m) m = PB(c); return m; }
static inline int is_light(u32 c) { return c_min(c) > 215 && c_max(c) - c_min(c) < 30; }
static inline int is_green(u32 c) { return PG(c) > 200 && PR(c) < 150 && PB(c) < 150; }
static inline int is_yellow(u32 c) { return PR(c) > 215 && PG(c) > 170 && PG(c) < 240 && PB(c) < 70; }
static inline int is_orange(u32 c) { return PR(c) > 215 && PG(c) > 140 && PG(c) < 235 && PB(c) < 70; }
static inline int is_grey(u32 c) { return c_min(c) > 195 && c_max(c) < 236 && c_max(c) - c_min(c) < 12; }
static inline int is_btn_yellow(u32 c) { return PR(c) > 215 && PG(c) > 170 && PB(c) < 70; }   // the arrow buttons' yellow reaches green 246
static inline int is_dark_red(u32 c) { return PR(c) > 70 && PR(c) < 170 && PG(c) < 60 && PB(c) < 60; }
// the same buttons dimmed (no item can be swapped: Mystery Boxes, Toad Houses): pale yellow, olive arrows
static inline int is_dim_btn(u32 c) { return PR(c) > 235 && PG(c) > 235 && PB(c) > 115 && PB(c) < 200; }
static inline int is_dim_arrow(u32 c) { return PR(c) > 185 && PR(c) < 245 && PG(c) > 165 && PG(c) < 235 && PB(c) > 55 && PB(c) < 145 && PR(c) - PB(c) > 70; }
static inline int msr_bottom_kind(const BottomScreen* screen, int* files_rule) {
    if (is_green(bottom_pixel(screen, 4, 4)) && is_green(bottom_pixel(screen, 4, 30)) && is_green(bottom_pixel(screen, 316, 30)) &&
        is_light(bottom_pixel(screen, 8, 120)) && is_light(bottom_pixel(screen, 312, 120)) && is_light(bottom_pixel(screen, 20, 100))) return BK_HUD;
    // the bar takes each world's colour (green only in World 1: blue, orange, grey, near-white ...
    // elsewhere, so the item box was missing from the top screen past World 1, user 11-23); the item
    // box's yellow ring on the light sheet is the same in every course (checked on 130 course and
    // 900 other bottom screens from the sweeps: no other screen has it)
    if (is_yellow(bottom_pixel(screen, 160, 58)) && is_yellow(bottom_pixel(screen, 160, 198)) && is_yellow(bottom_pixel(screen, 90, 128)) && is_yellow(bottom_pixel(screen, 230, 128)) &&
        is_light(bottom_pixel(screen, 8, 120)) && is_light(bottom_pixel(screen, 20, 100))) return BK_HUD;
    // with the item box empty its ring is grey ("NO ITEM"), so past World 1 neither rule above held and the
    // course HUD was missing from the top screen (tester 11-30; the item cheat kept the box full in our own
    // rounds). The box's two arrow buttons (yellow, dark red arrows) are there in every course: on the
    // light sheet, under a bar of one colour that is not light (the album's arrow buttons sit elsewhere on
    // an all-light sheet). Probe S4-1 with the box empty, and no other screen of the probe runs, 11-30.
    {
        u32 b0 = bottom_pixel(screen, 4, 4), b1 = bottom_pixel(screen, 316, 30);
        int bar = abs(PR(b0) - PR(b1)) + abs(PG(b0) - PG(b1)) + abs(PB(b0) - PB(b1)) < 24 && !is_light(b0);
        int sheet = is_light(bottom_pixel(screen, 8, 120)) && is_light(bottom_pixel(screen, 20, 100)) && is_light(bottom_pixel(screen, 8, 200));
        if (bar && sheet && is_btn_yellow(bottom_pixel(screen, 270, 162)) && is_btn_yellow(bottom_pixel(screen, 287, 145)) && is_btn_yellow(bottom_pixel(screen, 255, 207)) &&
            is_btn_yellow(bottom_pixel(screen, 240, 190)) && is_dark_red(bottom_pixel(screen, 290, 163)) && is_dark_red(bottom_pixel(screen, 236, 207))) return BK_HUD;
        // In Mystery Boxes and Toad Houses the buttons are dimmed, so with the box empty past World 1 the HUD was
        // missing there with the game's own textures (user 11-30; the HD pack's buttons passed the rule above).
        // Probe: the 24 bottom pictures of World 1's box, none of 422 others.
        if (bar && sheet && is_dim_btn(bottom_pixel(screen, 270, 162)) && is_dim_btn(bottom_pixel(screen, 287, 145)) && is_dim_btn(bottom_pixel(screen, 255, 207)) &&
            is_dim_btn(bottom_pixel(screen, 240, 190)) && is_dim_arrow(bottom_pixel(screen, 290, 163)) && is_dim_arrow(bottom_pixel(screen, 236, 207))) return BK_HUD;
    }
    if (is_yellow(bottom_pixel(screen, 4, 4)) && is_yellow(bottom_pixel(screen, 8, 120)) && is_yellow(bottom_pixel(screen, 312, 120)) && is_yellow(bottom_pixel(screen, 8, 200)) && is_yellow(bottom_pixel(screen, 312, 200))) {
        int d = 0;
        for (int y = 8; y < 34; y += 2) for (int x = 10; x < 90; x += 2) if (c_max(bottom_pixel(screen, x, y)) < 70) d++;
        if (d >= 15) return BK_PAUSE;
    }
    // (both: the white margin left of the files as well; entering a course the bottom screen is all
    // yellow with a light corner for a few pictures, which the list's first rule took, run474)
    int margin = is_light(bottom_pixel(screen, 4, 60)) && is_light(bottom_pixel(screen, 4, 120));
    if (margin && is_light(bottom_pixel(screen, 4, 4)) && is_orange(bottom_pixel(screen, 160, 60)) && is_orange(bottom_pixel(screen, 300, 60)) && is_orange(bottom_pixel(screen, 160, 127))) { *files_rule = 1; return BK_FILES; }
    if (margin && is_light(bottom_pixel(screen, 4, 4)) && is_orange(bottom_pixel(screen, 300, 232))) {   // the file to copy over (run465): the source file's row is white
        int orange = 0, ok = 1;
        for (int k = 0; k < 3; k++) { u32 c = bottom_pixel(screen, 160, 60 + 64 * k); if (is_orange(c)) orange++; else if (!is_light(c)) ok = 0; }
        if (ok && orange >= 2) { *files_rule = 2; return BK_FILES; }
    }
    // a file's own screen (the file select's options button, console run463): Copy and Erase in an
    // orange frame over a light sheet
    if (is_orange(bottom_pixel(screen, 4, 4)) && is_orange(bottom_pixel(screen, 4, 120)) && is_orange(bottom_pixel(screen, 316, 120)) && is_light(bottom_pixel(screen, 160, 60)) &&
        is_light(bottom_pixel(screen, 300, 60)) && is_light(bottom_pixel(screen, 160, 127)) && is_light(bottom_pixel(screen, 150, 100)) && is_light(bottom_pixel(screen, 150, 150))) return BK_INFO;   // (not near the counts: a finished file's crown and stars reach further, run476)
    if (is_grey(bottom_pixel(screen, 20, 100)) && is_grey(bottom_pixel(screen, 300, 100)) && is_grey(bottom_pixel(screen, 20, 150)) && is_grey(bottom_pixel(screen, 300, 150)) && c_max(bottom_pixel(screen, 1, 1)) < 190) return BK_DIALOG;
    return BK_NONE;
}
