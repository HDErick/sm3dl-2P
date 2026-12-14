#ifndef MSR_PLAYER_PICKER_H
#define MSR_PLAYER_PICKER_H

#include "msr_cpu.h"

#define MSR_PICKER_WIDTH 320
#define MSR_PICKER_HEIGHT 240

void msr_player_picker_enable(void);
u32 msr_player_picker_frame(void);
int msr_player_picker_selection(void);
int msr_player_picker_confirm(Cpu* cpu, u32 file_menu);
int msr_player_picker_poll(u32 buttons, s16 x, s16 y, int touch, u16 tx, u16 ty);
void msr_player_picker_set_wipe(u32 actor, int white);
void msr_player_picker_update_wipe(u32 actor, int finished);
#ifdef __SWITCH__
int msr_player_picker_take_controller_request(void);
void msr_player_picker_finish_controller_setup(int confirmed);
int msr_player_picker_players(void);
#endif
// Windows uses top-down BGRX. The Switch upload uses bottom-up RGBA.
void msr_player_picker_draw(u32* pixels, u32 frame, int switch_upload);

#endif
