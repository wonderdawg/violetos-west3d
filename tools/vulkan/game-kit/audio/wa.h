/* A small Web Audio engine: Chrome's node graph and sums, without a browser.
 *
 * Two threads. The script thread calls everything except wa_render; the render
 * thread calls only wa_render. They share two single-writer queues and a few
 * atomics, never a lock (the reason is at the top of wa.c).
 * Times are seconds on the context clock, wa_time(). */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { WA_QUANTUM = 128, WA_RATE = 48000, WA_NODES = 1024 };
typedef struct Wa Wa;
typedef int WaNode; /* 0 is the destination, negative means the pool is full */

typedef enum { WA_DESTINATION, WA_GAIN, WA_BIQUAD, WA_OSCILLATOR, WA_DELAY, WA_PANNER, WA_SOURCE, WA_COMPRESSOR, WA_TYPES } WaType;
/* Parameters by node type. */
enum { WA_GAIN_GAIN = 0 };
enum { WA_BIQUAD_FREQUENCY, WA_BIQUAD_DETUNE, WA_BIQUAD_Q, WA_BIQUAD_GAIN };
enum { WA_OSC_FREQUENCY, WA_OSC_DETUNE };
enum { WA_DELAY_TIME = 0 };
enum { WA_PAN = 0 };
enum { WA_SOURCE_RATE, WA_SOURCE_DETUNE };
enum { WA_COMP_THRESHOLD, WA_COMP_KNEE, WA_COMP_RATIO, WA_COMP_ATTACK, WA_COMP_RELEASE };
enum { WA_PARAMS = 5 };
/* wa_kind values. */
enum { WA_LOWPASS, WA_HIGHPASS, WA_BANDPASS, WA_LOWSHELF, WA_HIGHSHELF, WA_PEAKING, WA_NOTCH, WA_ALLPASS };
enum { WA_SINE, WA_SQUARE, WA_SAWTOOTH, WA_TRIANGLE, WA_SHAPES };

Wa *wa_new(void);
void wa_free(Wa *);                  /* after the render thread has stopped */

/* ---- Script thread ---- */
/* Calls are held back until wa_flush, so a whole sound starts in one quantum. */
void wa_flush(Wa *);
double wa_time(const Wa *);
void wa_suspend(Wa *, int on);       /* the clock and all sound stop; the graph can still change */
int wa_suspended(const Wa *);
WaNode wa_create(Wa *, WaType, double max_delay); /* max_delay: WA_DELAY only, seconds */
/* The script is finished with the node. It is freed once nothing feeds it, it
 * is not playing and its tail has died away. */
void wa_release(Wa *, WaNode);
void wa_connect(Wa *, WaNode from, WaNode to);
void wa_connect_param(Wa *, WaNode from, WaNode to, int param);
void wa_disconnect(Wa *, WaNode from, WaNode to); /* to = -1: every connection */
void wa_kind(Wa *, WaNode, int kind);             /* filter type or oscillator shape */

/* Shared, counted sample data. Fill it before the source starts. */
typedef struct WaBuffer { unsigned channels, frames, rate; _Atomic int refs; float data[]; } WaBuffer;
WaBuffer *wa_buffer(unsigned channels, unsigned frames, unsigned rate); /* zeros, one reference */
void wa_buffer_drop(WaBuffer *);
static inline float *wa_channel(WaBuffer *b, unsigned c) { return b->data + (size_t)c * b->frames; }
void wa_set_buffer(Wa *, WaNode, WaBuffer *);     /* once per source */
void wa_loop(Wa *, WaNode, int on, double start, double end);
void wa_start(Wa *, WaNode, double when, double offset, double duration); /* duration < 0: to the end */
void wa_stop(Wa *, WaNode, double when);
WaNode wa_next_ended(Wa *);          /* a source that finished, or -1. Call regularly: it also recycles nodes. */

void wa_set(Wa *, WaNode, int param, float value);  /* param.value = value */
float wa_get(const Wa *, WaNode, int param);
void wa_set_at(Wa *, WaNode, int param, float value, double t);
void wa_linear_to(Wa *, WaNode, int param, float value, double t);
void wa_exponential_to(Wa *, WaNode, int param, float value, double t);
void wa_target_at(Wa *, WaNode, int param, float target, double t, double tau);
void wa_cancel(Wa *, WaNode, int param, double t);
void wa_cancel_hold(Wa *, WaNode, int param, double t);
void wa_param_range(WaType, int param, float *initial, float *low, float *high);
float wa_reduction(const Wa *, WaNode); /* compressor meter, dB */
/* Nodes in use, and calls lost because a fixed pool or the queue was full. */
void wa_stats(Wa *, int *nodes, unsigned *lost);

/* ---- Render thread ---- */
/* frames must be a multiple of WA_QUANTUM; out is interleaved stereo.
 * Returns the frames rendered: 0 while suspended, when out is silence. */
int wa_render(Wa *, float *out, int frames);
