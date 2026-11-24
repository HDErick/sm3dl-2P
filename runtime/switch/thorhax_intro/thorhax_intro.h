// Thorhax intro: the short video every Thorhax port shows at startup (Switch only; elsewhere it does nothing).
// See README.md; the module comes from the other ports, with this port's log and hold.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Starts the intro on its own threads and returns at once, so the port loads while it plays. It draws on the default
// window with a CPU framebuffer and plays its sound through audout: until thorhax_intro_playing() is 0 nothing else may
// use the window or audout. Call it on the main thread, with the controllers set up and the window made
// (nwindowGetDefault). The first kUnskippableSeconds cannot be skipped; after that any button ends it. - and + together
// end it at any time.
void thorhax_intro_start(void);
int thorhax_intro_playing(void);
// Ends it if it still plays and waits for its threads (they must be gone before the NRO is unloaded).
void thorhax_intro_finish(void);

#ifdef __cplusplus
}
#endif
