#ifndef XHISPER_UI_H
#define XHISPER_UI_H

#include "common.h"

int  ui_init(HINSTANCE hInst);
void ui_shutdown(void);

/* Thread-safe: set state and refresh UI (safe to call from worker threads). */
void app_set_state(int st);

/* Toggle dictation based on current state (hotkey / tray action). */
void app_toggle(void);

/* Re-register the global hotkey from current config. */
void ui_apply_hotkey(void);

/* Show/hide + reposition the floating bar per config. */
void ui_apply_bar(void);

/* Flash the "no speech" state on the bar (safe from worker threads). */
void ui_signal_empty(void);

#endif
