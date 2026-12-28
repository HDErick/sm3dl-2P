#ifndef MSR_COOP_HUD_H
#define MSR_COOP_HUD_H

enum { COOP_HUD_SLOTS = 2, COOP_HUD_ART_COUNT = 4 };
typedef struct {
    int x, y, icon;
    unsigned opacity;
} CoopHudSprite;

#ifdef __SWITCH__
void msr_coop_hud_publish(void);
void msr_coop_hud_snapshot(CoopHudSprite sprites[COOP_HUD_SLOTS]);
const unsigned char* msr_coop_hud_art(int icon, int* width, int* height);
#endif

#endif
