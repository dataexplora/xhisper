#ifndef XHISPER_AUDIO_H
#define XHISPER_AUDIO_H

#include "common.h"

/* Start capturing on a worker thread (state must be IDLE). */
int  audio_start(void);
/* Signal the worker to stop recording; it then finalizes + runs the
 * transcription/typing pipeline and returns to IDLE on its own. */
void audio_stop(void);

/* Access the finalized recording (16-bit mono PCM at audio_rate()).
 * Valid only after recording finished, on the worker thread. */
const int16_t *audio_pcm(void);
size_t         audio_pcm_count(void);
int            audio_rate(void);

/* Peak amplitude of the whole finalized recording, in dBFS (<=0). */
double         audio_peak_dbfs(void);

#endif
