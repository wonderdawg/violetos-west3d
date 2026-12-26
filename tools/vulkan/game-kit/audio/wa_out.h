/* Plays a Wa on the phone's speaker, and writes WAV files in tests. */
#pragma once
#include <stdint.h>
#include "wa.h"

typedef struct WaOut WaOut;
typedef struct {
  uint64_t frames; unsigned underruns, errors; int device;
  double load;        /* time spent rendering, as a share of the sound's length. Violet has no clock for a thread's
                       * own CPU time, so there this also counts the time other threads took the core */
  double undisturbed; /* the same from the fastest of every 8 blocks: nearer to what the engine itself costs */
  double worst_ms;    /* the longest it took to render one block, which lasts 5.3 ms */
  double ahead_ms;    /* sound kept queued just now */
} WaOutStats;

/* Starts the output thread, the only caller of wa_render. latency_ms is how much
 * sound is queued ahead, 0 for the default 32. After running out, or nearly, the
 * thread keeps up to 64 ms more, and goes back once it is woken in time again. Below about 25 another app's
 * sound can push this one off its place in the mixer. Without a speaker the
 * thread still keeps time, so sounds end when they should. NULL = no memory. */
WaOut *wa_out_start(Wa *, int latency_ms);
void wa_out_pause(WaOut *, int on);  /* the app left the front; wa_suspend pauses too */
WaOutStats wa_out_stats(const WaOut *);
void wa_out_stop(WaOut *);           /* fades out, joins the thread, closes the device */

/* 16-bit stereo at 48 kHz. Returns 0 when written. */
int wa_wav(const char *path, const float *interleaved, unsigned frames);
