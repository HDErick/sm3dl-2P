#ifndef MSR_PLAYER_PICKER_H
#define MSR_PLAYER_PICKER_H

#include "msr_cpu.h"

#define MSR_PICKER_WIDTH 320
#define MSR_PICKER_HEIGHT 240

void msr_player_picker_enable(void);
int msr_player_picker_selection(void);
int msr_player_picker_confirm(Cpu* cpu, u32 file_menu);
int msr_player_picker_poll(u32 buttons, s16 x, s16 y, int touch, u16 tx, u16 ty);
// Windows uses top-down BGRX. The Switch upload uses bottom-up RGBA.
void msr_player_picker_draw(u32* pixels, int selection, int switch_upload);

#endif
