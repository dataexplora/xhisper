#ifndef XHISPER_CONFIG_H
#define XHISPER_CONFIG_H

#include "common.h"

/* Fill cfg with built-in defaults. */
void config_defaults(Config *cfg);

/* Resolve config/temp paths into g_app and create the config + temp dirs.
 * Writes a default xhisperrc/env on first run if missing. */
void config_init_paths(void);

/* (Re)load xhisperrc + env from disk into g_app.cfg. Safe to call repeatedly. */
void config_load(void);

#endif
