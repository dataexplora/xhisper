#ifndef XHISPER_SYSTEM_H
#define XHISPER_SYSTEM_H

#include "common.h"

/* Acquire the single-instance mutex. Returns 0 if another instance already runs. */
int  system_single_instance(void);

/* Per-user autostart via HKCU\...\Run. */
int  autostart_is_enabled(void);
void autostart_set(int enable);

/* Add a Windows Firewall allow rule for this exe (best-effort, needs elevation). */
void firewall_whitelist(void);

/* Open the config directory in Explorer. */
void system_open_config_dir(void);

/* Background watcher: posts WM_XH_CONFIG to main window when cfg dir changes. */
void watcher_start(void);
void watcher_stop(void);

#endif
