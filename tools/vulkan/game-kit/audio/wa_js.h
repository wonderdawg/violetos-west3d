/* Web Audio for QuickJS, on wa.h: AudioContext, webkitAudioContext and an
 * OfflineAudioContext that only decodes. One script context per process.
 * Everything here belongs to the script thread. */
#pragma once
#include "quickjs.h"
#include "wa.h"

void wa_js_init(JSContext *, JSValueConst global);
/* Once a frame, and after running a batch of script: sends the graph calls made
 * since the last time, calls onended, and settles decodeAudioData. The caller
 * then runs QuickJS's pending jobs, as after any call into script. */
void wa_js_poll(JSContext *);
void wa_js_free(JSContext *); /* before JS_FreeContext */

/* The host's part. A sound file is matched to samples converted at build time:
 * returns 0 and malloc'd, interleaved PCM that wa_js frees, or nonzero if unknown.
 * Give 48 kHz: Chrome resamples on decoding, this does not. wa_decode_buffer, if set, is
 * asked first and hands over a finished buffer, so that a long recording is not copied. */
extern int (*wa_decode)(const void *bytes, size_t n, float **pcm, unsigned *frames, unsigned *channels, unsigned *rate);
extern WaBuffer *(*wa_decode_buffer)(const void *bytes, size_t n);
extern void (*wa_js_opened)(Wa *); /* new AudioContext(): start the output thread */
extern void (*wa_js_closed)(Wa *); /* close(): stop it before returning */
