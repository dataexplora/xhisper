#ifndef XHISPER_TRANSCRIBE_H
#define XHISPER_TRANSCRIBE_H

#include "common.h"

/* Called by the audio worker after recording finished: checks silence,
 * transcribes the captured PCM (chunked in parallel if long), types the
 * result at the cursor, and saves it for recovery. Manages TRANSCRIBING
 * state; leaves final IDLE transition to the caller. */
void transcribe_and_type(void);

/* Load the persisted active-key index (el_active) at startup. */
void keystate_load(void);

#endif
