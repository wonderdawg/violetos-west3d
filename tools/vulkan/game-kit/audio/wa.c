/* The sums follow Chrome's (Blink) so that a game mixed there sounds the same here. The compressor is adapted
 * from Blink's: Copyright (C) 2011 Google Inc. All rights reserved. Its licence is in LICENSE-blink.txt.
 *
 * Why queues and not a lock: one cue makes 50 or more graph calls. Under a lock
 * the render thread would wait for a script thread that may itself be waiting
 * for the CPU, and the speaker would run dry. Here the render thread alone owns
 * the graph. The script thread owns the slots' identities (`Handle`), posts
 * commands, and gets a note back when a source ends or a slot is free again.
 * Only the script thread calls malloc and free. */
#include "wa.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

/* Chrome rounds after every multiply. A fused multiply-add would move sounds that
 * start exactly on a frame a hair off it. */
#pragma STDC FP_CONTRACT OFF

enum { N = WA_QUANTUM, EDGES = 4096, EVENTS = 8192, COMMANDS = 8192, NOTES = 4096, PRE_DELAY = 288, PRE_MASK = 1023 };
enum { TABLE = 4096, ROWS = 36 };
#define PI 3.14159265358979323846

/* ---- Shared types ---- */
typedef enum { CREATE, RELEASE, CONNECT, DISCONNECT, KIND, BUFFER, LOOP, START, STOP, SET, AT, CANCEL, HOLD } Op;
typedef struct { uint8_t op, kind; int8_t param; uint16_t node, other; float value, tau; double a, b, c; void *data; } Command;
typedef struct { uint16_t node; uint8_t freed; } Note;

typedef enum { EV_SET, EV_LINEAR, EV_EXPONENTIAL, EV_TARGET, EV_HOLD } EventType;
/* EV_HOLD stops what came before it. If that was a ramp, `ramp`, `to` and `end` keep it. */
typedef struct { double time, end, grow, reach; uint64_t due; float value, tau, to; uint8_t type, ramp, held, used; int16_t next; } Event;
typedef struct { float value, low, high; int16_t events, inputs; uint64_t until; /* until: the frame before which no event moves the value */
  /* A ramp or approach that fills whole blocks is worked out once, then carried on up to
   * `along` without a look at the events: from value v, each sample adds or multiplies by a step. */
  enum { NO_RUN, LINE, GROWTH, APPROACH } run; int16_t runner; uint64_t along; float each; } Param;
typedef struct { int16_t from, to, next_in, next_out; int8_t param; } Edge;

typedef float F4 __attribute__((vector_size(16))); /* one NEON register */
typedef float F2 __attribute__((vector_size(8)));
typedef int32_t I4 __attribute__((vector_size(16)));
typedef uint32_t U4 __attribute__((vector_size(16)));
typedef double D2 __attribute__((vector_size(16)));
typedef struct { double b0, b1, b2, a1, a2; } Biquad;
typedef struct { double b0[N], b1[N], b2[N], a1[N], a2[N]; } Biquads;
typedef struct { double x1, x2, y1, y2; } History;
typedef struct { unsigned size, at, quiet; float most; float data[]; } Line; /* two channels */
typedef struct {
  float threshold, knee, ratio, k, linear_threshold, knee_end, knee_end_db, knee_end_out_db, slope, makeup;
  float average, gain, worst_attack, slowest;
  unsigned read, write, quiet;
  float delay[2][PRE_MASK + 1];
} Squash;
typedef struct { float *rows[ROWS]; float data[]; } Waves; /* each row holds TABLE + 1 samples */

/* Where a node's sound is: a block times a factor for each side, the same block
 * twice when mono. Fixed gains and panners only change the factors, and a sample
 * played at its own speed is read where it lies; whoever adds it up does the sums. */
typedef struct { const float *x[2]; float g[2]; } View;
typedef struct {
  uint8_t used, type, kind, channels, silent, released, loop, params;
  enum { IDLE, SCHEDULED, PLAYING, DONE } state;
  int16_t inputs, outputs;
  uint64_t pass;
  uint8_t busy, looped;               /* being worked out; part of a loop, so its block is always written to out */
  View view;
  uint8_t line; float ends[2];        /* the block is a straight line from ends[0] to ends[1], where the next one starts; out is not filled in */
  Param param[WA_PARAMS];
  double start, stop;                 /* seconds; stop < 0 when unknown */
  double first, end;                  /* the same as frames */
  double position, offset, duration, loop_start, loop_end;
  int grain;
  double cruise, clear; float speed, detune; /* the last block was all plain playing at this rate, and may go on up to `clear` */
  WaBuffer *buffer;
  union { struct { Biquad now; float f, detune, q, gain, last_q, last_gain; double r, A; int ready; History h[2]; } eq; struct { float at, l, r; int mono; } pan; Line *line; Squash *squash; struct { float js, jc; uint32_t step; } turn; } u;
  _Alignas(16) float out[2][N];
} Node;

typedef struct { uint8_t type, taken; WaBuffer *buffer; void *memory; float shadow[WA_PARAMS]; uint32_t posted[WA_PARAMS]; } Handle;

struct Wa {
  /* Render thread */
  Node node[WA_NODES];
  Edge edge[EDGES];
  Event event[EVENTS];
  int16_t free_edge, free_event;
  int top;                            /* slots at or above it were never used */
  uint64_t frame, pass;
  /* Crossing */
  _Alignas(64) _Atomic uint32_t posted;
  _Alignas(64) _Atomic uint32_t applied;
  _Atomic uint32_t noted, read;
  _Atomic uint64_t clock;
  _Atomic int paused;
  _Atomic unsigned lost;
  _Atomic float seen[WA_NODES][WA_PARAMS];
  _Atomic float reduction[WA_NODES];
  _Atomic(Waves *) waves[WA_SHAPES];
  Command command[COMMANDS];
  Note note[NOTES];
  /* Script thread */
  _Alignas(64) uint32_t head;
  Handle handle[WA_NODES];
  uint16_t spare[WA_NODES];
  int spares;
};

static const struct { uint8_t params; struct { float initial, low, high; } p[WA_PARAMS]; } SPEC[WA_TYPES] = {
#define ANY -3.4028235e38f, 3.4028235e38f
#define NYQUIST (WA_RATE / 2)
#define CENTS -153600, 153600
  [WA_GAIN] = {1, {{1, ANY}}},
  [WA_BIQUAD] = {4, {{350, 0, NYQUIST}, {0, CENTS}, {1, ANY}, {0, -3.4028235e38f, 1541}}},
  [WA_OSCILLATOR] = {2, {{440, -NYQUIST, NYQUIST}, {0, CENTS}}},
  [WA_DELAY] = {1, {{0, 0, 1}}},
  [WA_PANNER] = {1, {{0, -1, 1}}},
  [WA_SOURCE] = {2, {{1, ANY}, {0, ANY}}},
  [WA_COMPRESSOR] = {5, {{-24, -100, 0}, {30, 0, 40}, {12, 1, 20}, {.003f, 0, 1}, {.25f, 0, 1}}},
};
void wa_param_range(WaType type, int p, float *initial, float *low, float *high) {
  *initial = SPEC[type].p[p].initial; *low = SPEC[type].p[p].low; *high = SPEC[type].p[p].high;
}
static F4 load(const float *p) { F4 v; memcpy(&v, p, sizeof v); return v; }
static void store(float *p, F4 v) { memcpy(p, &v, sizeof v); }
static F4 narrow(D2 a, D2 b) { return __builtin_shufflevector(__builtin_convertvector(a, F2), __builtin_convertvector(b, F2), 0, 1, 2, 3); }
#define NODE __attribute__((noinline)) static /* keeps each node's big arrays off the others' stacks */
static F4 fraction(U4 v) { /* v / 2^32 */
#ifdef __aarch64__
  return (F4)vcvtq_n_f32_u32((uint32x4_t)v, 32);
#else
  return __builtin_convertvector(v, F4) * 0x1p-32f;
#endif
}
#define ALL(x) ((F4){0} + (x))
static F2 load2(const float *p) { F2 v; memcpy(&v, p, sizeof v); return v; }
static void store2(float *p, F2 v) { memcpy(p, &v, sizeof v); }
#define UNROLL _Pragma("clang loop unroll_count(4)")
static float clampf(float v, float low, float high) { return v < low ? low : v > high ? high : v; }

/* ---- Automation (render thread) ---- */
static double ramp_linear(double t, double v1, double t1, double v2, double t2) { return v1 + (v2 - v1) * (t - t1) / (t2 - t1); }
static double ramp_exponential(double t, float v1, double t1, float v2, double t2) {
  if (v1 * v2 <= 0 || t1 >= t2) return v1;
  return v1 * pow(v2 / v1, (t - t1) / (t2 - t1));
}
static void drop_events(Wa *w, int16_t first) {
  while (first >= 0) { int16_t next = w->event[first].next; w->event[first].next = w->free_event; w->free_event = first; first = next; }
}
static void insert_event(Wa *w, Param *p, Event e) {
  double now = (double)w->frame / WA_RATE;
  p->until = 0; p->run = NO_RUN;
  if (e.time < now) e.time = now;
  if (p->events < 0 && (e.type == EV_LINEAR || e.type == EV_EXPONENTIAL)) /* a first ramp starts here and now */
    insert_event(w, p, (Event){.time = now, .value = p->value, .type = EV_SET});
  int16_t i = w->free_event, *at = &p->events;
  if (i < 0) { atomic_fetch_add_explicit(&w->lost, 1, memory_order_relaxed); return; }
  w->free_event = w->event[i].next;
  while (*at >= 0 && w->event[*at].time <= e.time) at = &w->event[*at].next;
  e.next = *at; w->event[i] = e; *at = i;
  for (i = p->events; i >= 0; i = w->event[i].next) w->event[i].grow = 0;
}
static void cancel_events(Wa *w, Param *p, double t) {
  p->until = 0; p->run = NO_RUN;
  int16_t *at = &p->events;
  while (*at >= 0 && w->event[*at].time < t) at = &w->event[*at].next;
  drop_events(w, *at); *at = -1;
}
static void hold_events(Wa *w, Param *p, double t) {
  p->until = 0; p->run = NO_RUN;
  int16_t *at = &p->events, before = -1;
  while (*at >= 0 && w->event[*at].time <= t) { before = *at; at = &w->event[*at].next; }
  int target = before >= 0 && w->event[before].type == EV_TARGET;
  if (!target && *at < 0) return;
  Event hold = {.time = t, .type = EV_HOLD};
  int put = target;
  if (!target) {
    const Event *e = &w->event[*at];
    if (e->type == EV_LINEAR || e->type == EV_EXPONENTIAL) { hold.ramp = e->type; hold.to = e->value; hold.end = e->time; put = 1; }
  }
  drop_events(w, *at); *at = -1;
  if (put) insert_event(w, p, hold);
}
/* Chrome ends an approach once within e^-10 of its target. */
/* The last whole block before t is over by this frame; a block of slack keeps the edges for the careful code. */
static uint64_t quiet_until(double t) { t = floor(t * WA_RATE) - N; return t < 0 ? 0 : t > 1e15 ? UINT64_MAX : (uint64_t)t; }
static int arrived(float v, float target) { return v == target || fabsf(target - v) < 4.539992976248485e-5f * (target == 0 ? 1 : fabsf(v)); }
/* Values for n steps from the current frame, `step` frames apart in rate terms:
 * 1 for each sample, N for a parameter read once a quantum. Returns 0 if all n
 * would be p->value, and then leaves out alone. */
static int next_held(const Event *next) { return next && next->type == EV_HOLD; }
NODE int timeline(Wa *w, Param *p, int n, int step, float *out) {
  if (p->events < 0 || p->until >= w->frame + N) return 0;
  Event *ev = w->event;
  const double rate = WA_RATE;
  uint64_t frame = w->frame, start = frame, end = start + (uint64_t)n;
  int16_t last = p->events;
  while (ev[last].next >= 0) last = ev[last].next;
  if (ev[last].type != EV_TARGET && ev[last].time * rate <= (double)start - 1) {
    /* All over. The value stays where it got to, even if a later ramp was cancelled.
     * The last event stays too: a ramp added now starts from its time. */
    if (!ev[last].used && !(ev[last].type == EV_HOLD && !ev[last].held)) { p->value = ev[last].value; ev[last].used = 1; }
    while (p->events != last) { int16_t next = ev[p->events].next; ev[p->events].next = -1; drop_events(w, p->events); p->events = next; }
    p->until = UINT64_MAX;
    return 0;
  }
  if ((double)end / rate <= ev[p->events].time) { p->until = quiet_until(ev[p->events].time); return 0; }
  float v = p->value;
  int at = 0;
  double first = ceil(ev[p->events].time * rate);
  if (ev[p->events].time > (double)start / rate) {
    int to = first < (double)end ? (int)(first - (double)start) : n;
    for (; at < to; at++) out[at] = v;
    frame = start + (uint64_t)at;
  }
  int steady = 0; uint64_t steady_until = 0;
  int16_t past = -1, before = -1; /* events up to `past` are finished with */
  for (int16_t i = p->events; i >= 0 && at < n; before = i, i = ev[i].next) {
    Event *e = &ev[i], *next = e->next >= 0 ? &ev[e->next] : NULL;
    double now = (double)frame / rate;
    if (next && next->time * rate < (double)frame) {
      double f = e->time * rate;
      if (!(e->type == EV_SET && f > (double)frame - 1 && f <= (double)frame)) { past = i; continue; }
    }
    int type = next ? next->type : -1;
    e->used = 1;
    if (e->type == EV_TARGET && (type == EV_LINEAR || type == EV_EXPONENTIAL)) {
      /* The ramp takes over from wherever the approach has reached. */
      if (e->time * rate > (double)frame - 1) v = (float)(e->value + (v - e->value) * exp(-(now - e->time) / e->tau));
      else v += (e->value - v) * (float)(1 - exp(-step / (rate * e->tau)));
      *e = (Event){.time = now, .value = v, .type = EV_SET, .next = e->next};
    }
    float to_value = next ? next->value : e->value;
    double to_time = next ? next->time : (double)end / rate + 1;
    if (type == EV_HOLD && next->ramp) {
      type = next->ramp;
      if (!next->held) {
        next->value = (float)(type == EV_LINEAR ? ramp_linear(next->time, e->value, e->time, next->to, next->end)
                                                : ramp_exponential(next->time, e->value, e->time, next->to, next->end));
        next->held = 1;
      }
      to_value = next->value;
    }
    double until = ceil(to_time * rate) - (double)start;
    int to = until < n ? (int)until : n;
    const int whole = p->high > 1e30f && at == 0 && to == N && !next_held(next); /* only gains: other parameters need more than floats */
    if (type == EV_LINEAR) {
      const float k = to_time > e->time ? 1 / (float)(to_time - e->time) : 0, rise = to_value - e->value;
      if (p->high > 1e30f && to - at == N) { /* a gain: floats will do */
        const float d = (float)(k / rate) * rise; F4 four = e->value + (float)((now - e->time) * k) * rise + (F4){0, 1, 2, 3} * d;
        UNROLL for (; at < to; at += 4, four += 4 * d) store(out + at, four);
      }
      D2 f = ((double)(start + (uint64_t)at) / rate - e->time) * k + (D2){0, 1} * (k / rate), g = f + 2 * (k / rate);
      UNROLL for (; at + 4 <= to; at += 4, f += 4 * (k / rate), g += 4 * (k / rate)) store(out + at, e->value + narrow(f, g) * rise);
      for (; at < to; at++) { float x = (float)(((double)(start + (uint64_t)at) / rate - e->time) * k); out[at] = e->value + x * rise; }
      if (at) v = out[at - 1];
      if (whole) { p->run = LINE; p->runner = i; p->along = quiet_until(to_time); p->each = (float)(k / rate); }
    } else if (type == EV_EXPONENTIAL) {
      if (e->value * to_value <= 0 || e->time >= to_time) { v = e->value; for (; at < to; at++) out[at] = v; }
      else if (at < to) {
        if (e->due != frame || !e->grow) { /* else carry on from the last quantum */
          e->grow = pow(to_value / e->value, 1 / ((to_time - e->time) * rate)); e->reach = ramp_exponential(now, e->value, e->time, to_value, to_time);
        }
        const double m = e->grow; double x = e->reach;
        const double m2 = m * m;
        if (p->high > 1e30f && to - at == N) {
          F4 four = {(float)x, (float)(x * m), (float)(x * m2), (float)(x * m2 * m)}; const float m4 = (float)(m2 * m2);
          UNROLL for (; at < to; at += 4, four *= m4) store(out + at, four);
          const double m16 = m2 * m2 * m2 * m2 * m2 * m2 * m2 * m2, m64 = m16 * m16 * m16 * m16; x *= m64 * m64;
        }
        D2 a = {x, x * m}, b = a * m2;
        UNROLL for (; at + 4 <= to; at += 4, a *= m2 * m2, b *= m2 * m2) store(out + at, narrow(a, b));
        for (x = a[0]; at < to; at++, x *= m) out[at] = (float)x;
        v = out[at - 1]; e->reach = x; e->due = start + (uint64_t)at;
        if ((double)(start + (uint64_t)at) > to_time * rate - .5) v = to_value;
        if (whole) { p->run = GROWTH; p->runner = i; p->along = quiet_until(to_time); }
      }
    } else if (e->type == EV_TARGET) {
      /* Even with nothing left to fill Chrome takes a step here, and another at a
       * hold. It is a small jump, but a held trigger repeats it several times a second. */
      const float target = e->value, c = (float)(1 - exp(-step / (rate * e->tau)));
      double begin = e->time * rate;
      if (begin <= (double)frame && (double)frame < begin + 1) v = (float)(target + (v - target) * exp(-(now - e->time) / e->tau));
      else v += (target - v) * c;
      if (now > e->time + 10 * (double)e->tau || arrived(v, target)) { v = target; if (!at && to == n) { steady = 1; steady_until = next ? quiet_until(next->time) : 0; if (!next) *e = (Event){.time = e->time, .value = v, .type = EV_SET, .used = 1, .next = -1}; break; } for (; at < to; at++) out[at] = v; }
      else if (!at && to == n && v + (target - v) * c == v) { steady = 1; steady_until = next ? quiet_until(next->time) : 0; break; } /* a step too small to change a float */
      else UNROLL for (; at < to; at++) { out[at] = v; v += (target - v) * c; }
      if (at) v = out[at - 1];
      if (whole && begin < (double)start) { p->run = APPROACH; p->runner = i; p->along = quiet_until(fmin(to_time, e->time + 10 * (double)e->tau)); if (!next) p->along = quiet_until(e->time + 10 * (double)e->tau); p->each = c; }
      if (!next && v == target) *e = (Event){.time = e->time, .value = v, .type = EV_SET, .used = 1, .next = -1};
    } else if (e->type == EV_HOLD) {
      double f = e->time * rate;
      if (e->held) v = e->value;
      else if (before >= 0 && ev[before].type == EV_TARGET && f <= (double)frame && (double)frame < f + 1)
        v += (ev[before].value - v) * (float)(1 - exp(-step / (rate * ev[before].tau)));
      for (; at < to; at++) out[at] = v;
    } else {
      v = e->value;
      if (!at && to == n) { steady = 1; steady_until = next ? quiet_until(next->time) : 0; break; } /* the usual case between the ends of an envelope */
      for (; at < to; at++) out[at] = v;
    }
    if (start + (uint64_t)at > frame) frame = start + (uint64_t)at;
  }
  if (!steady) for (; at < n; at++) out[at] = v;
  p->value = v;
  if (steady) p->until = steady_until;
  if (past >= 0) {
    int16_t rest = ev[past].next, i = p->events;
    ev[past].next = -1; drop_events(w, i); p->events = rest;
  }
  return !steady;
}

NODE void work(Wa *, Node *);
static inline void pull(Wa *w, Node *n) { if (n->pass != w->pass || n->busy) work(w, n); }
static void rule(const float ends[2], float *out) {
  const float d = (ends[1] - ends[0]) / N; F4 v = ends[0] + (F4){0, 1, 2, 3} * d;
  UNROLL for (int i = 0; i < N; i += 4, v += 4 * d) store(out + i, v);
}
static void solid(Node *n) { if (n->line) { rule(n->ends, n->out[0]); n->line = 0; n->view = (View){{n->out[0], n->out[0]}, {1, 1}}; } }
static void scale(float *y, const float *x, float g) { UNROLL for (int i = 0; i < N; i += 4) store(y + i, load(x + i) * g); }
/* Does the view's sums, into the node's own block, for a node that wants plain samples. */
static void plain(Node *n, View *v) {
  const int same = v->x[0] == v->x[1] && v->g[0] == v->g[1];
  for (int c = 0; c < 2 - same; c++) if (v->g[c] != 1) { const float *x = v->x[c]; if (c && x == n->out[0]) x = v->x[1]; scale(n->out[c], x, v->g[c]); v->x[c] = n->out[c]; v->g[c] = 1; }
  if (same) { v->x[1] = v->x[0]; v->g[1] = 1; }
}
static int holds(const Wa *w, const Param *p) { return p->events < 0 || p->until >= w->frame + N; }
static int constant(const Wa *w, const Param *p) { return p->inputs < 0 && holds(w, p); }
/* A sample-rate parameter. Returns 1 when out varies; otherwise only out[0] is set. */
/* What a parameter does over this block when it is in the middle of a run: its first four values and the
 * step to the next four, added or multiplied. An approach is a multiplied distance from `target`. */
typedef struct { F4 four, step; float target; int grows; } Run;
static int running(Wa *w, Param *p, Run *r) {
  if (!p->run || p->inputs >= 0) return 0;
  if (w->frame + N > p->along) { p->run = NO_RUN; return 0; }
  Event *e = &w->event[p->runner];
  r->target = 0; r->grows = p->run != LINE;
  if (p->run == LINE) {
    const float rise = w->event[e->next].value - e->value, d = p->each * rise;
    r->four = e->value + (float)(((double)w->frame / WA_RATE - e->time) * p->each * WA_RATE) * rise + (F4){0, 1, 2, 3} * d; r->step = ALL(4 * d);
    p->value = r->four[0] + (N - 1) * d;
  } else if (p->run == GROWTH) {
    const double m = e->grow, m2 = m * m, m4 = m2 * m2, m16 = m4 * m4 * m4 * m4, m64 = m16 * m16 * m16 * m16, x = e->reach;
    r->four = (F4){(float)x, (float)(x * m), (float)(x * m2), (float)(x * m2 * m)}; r->step = ALL((float)m4);
    e->reach = x * m64 * m64; e->due = w->frame + N;
    p->value = (float)(e->reach / m);
  } else {
    const float target = e->value, far = p->value - target;
    if (fabsf(far * p->each) < 3e-6f * fabsf(p->value) || arrived(p->value - far * p->each, target)) { p->run = NO_RUN; return 0; } /* the last steps are taken one by one */
    const double m = 1 - (double)p->each, m2 = m * m, m4 = m2 * m2, m16 = m4 * m4 * m4 * m4, m64 = m16 * m16 * m16 * m16;
    r->target = target; r->four = far * (F4){(float)m, (float)m2, (float)(m2 * m), (float)m4}; r->step = ALL((float)m4);
    p->value = target + far * (float)(m64 * m64);
  }
  return 1;
}
NODE int changing(Wa *w, Node *n, int which, float *out) {
  Param *p = &n->param[which];
  int varies = timeline(w, p, N, 1, out);
  atomic_store_explicit(&w->seen[n - w->node][which], p->value, memory_order_relaxed);
  if (varies) {
    const float low = p->low, high = p->high;
    if (high < 1e30f) for (int i = 0; i < N; i++) out[i] = fminf(fmaxf(out[i], low), high);
  } else out[0] = clampf(p->value, p->low, p->high);
  for (int e = p->inputs; e >= 0; e = w->edge[e].next_in) {
    Node *from = &w->node[w->edge[e].from];
    pull(w, from);
    if (from->silent) continue;
    solid(from);
    if (from->channels == 1) {
      const F4 still = ALL(out[0]); const float *x = from->view.x[0], g = from->view.g[0];
      if (varies) UNROLL for (int i = 0; i < N; i += 4) store(out + i, load(out + i) + load(x + i) * g);
      else UNROLL for (int i = 0; i < N; i += 4) store(out + i, still + load(x + i) * g);
      varies = 1; continue;
    }
    if (!varies) { for (int i = 1; i < N; i++) out[i] = out[0]; varies = 1; }
    for (int i = 0; i < N; i++) out[i] += .5f * (from->view.x[0][i] * from->view.g[0] + from->view.x[1][i] * from->view.g[1]);
  }
  const float low = p->low, high = p->high;
  if (varies && p->inputs >= 0 && high < 1e30f) for (int i = 0; i < N; i++) out[i] = fminf(fmaxf(out[i], low), high); /* and a NaN becomes low */
  return varies;
}
static inline int samples(Wa *w, Node *n, int which, float *out) {
  const Param *p = &n->param[which];
  if (!constant(w, p)) return changing(w, n, which, out);
  out[0] = clampf(p->value, p->low, p->high);
  return 0;
}
/* Whether a parameter only follows a straight line this quantum, as one moved by a slow oscillator does. */
static int glides(Wa *w, Node *n, int which, float ends[2]) {
  const Param *p = &n->param[which];
  if (p->inputs < 0 || w->edge[p->inputs].next_in >= 0 || !holds(w, p)) return 0;
  Node *from = &w->node[w->edge[p->inputs].from];
  pull(w, from);
  if (from->silent || !from->line) return 0;
  ends[0] = p->value + from->ends[0]; ends[1] = p->value + from->ends[1];
  return fminf(ends[0], ends[1]) >= p->low && fmaxf(ends[0], ends[1]) <= p->high;
}
/* A parameter read once a quantum. */
static float once(Wa *w, Node *n, int which) {
  Param *p = &n->param[which];
  if (constant(w, p)) return clampf(p->value, p->low, p->high);
  float v[N];
  if (!timeline(w, p, 1, N, v)) v[0] = p->value;
  atomic_store_explicit(&w->seen[n - w->node][which], p->value, memory_order_relaxed);
  for (int e = p->inputs; e >= 0; e = w->edge[e].next_in) {
    Node *from = &w->node[w->edge[e].from];
    pull(w, from);
    solid(from);
    if (!from->silent) v[0] += .5f * (from->view.x[0][0] * from->view.g[0] + from->view.x[1][0] * from->view.g[1]);
  }
  return clampf(v[0], p->low, p->high);
}

/* ---- Nodes ---- */
/* sin and cos over 0..pi, as series about pi/2: errors stay below 1e-13 and the loop vectorizes. */
static void sin_cos(int n, const double *restrict w, double *restrict s, double *restrict c) {
#pragma STDC FP_CONTRACT ON
  for (int i = 0; i < n; i++) {
    double x = w[i] - PI / 2, y = x * x;
    s[i] = 1 + y * (-1. / 2 + y * (1. / 24 + y * (-1. / 720 + y * (1. / 40320 + y * (-1. / 3628800 + y * (1. / 479001600 + y * (-1. / 87178291200. + y * (1. / 20922789888000. + y * (-1. / 6402373705728000.)))))))));
    c[i] = -x * (1 + y * (-1. / 6 + y * (1. / 120 + y * (-1. / 5040 + y * (1. / 362880 + y * (-1. / 39916800 + y * (1. / 6227020800. + y * (-1. / 1307674368000. + y * (1. / 355687428096000.)))))))));
  }
}
static Biquad scaled(double b0, double b1, double b2, double a0, double a1, double a2) {
  double k = 1 / a0;
  return (Biquad){b0 * k, b1 * k, b2 * k, a1 * k, a2 * k};
}
/* f is the cutoff over Nyquist, sn and c the sine and cosine of pi f, r is
 * 10^(Q/20) for low and high pass, A is 10^(gain/40). */
static Biquad design(int kind, double f, double sn, double c, double q, double r, double A) {
  const Biquad pass = {1, 0, 0, 0, 0}, mute = {0, 0, 0, 0, 0};
  double al;
  switch (kind) {
    case WA_LOWPASS: case WA_HIGHPASS: {
      int low = kind == WA_LOWPASS;
      if (f >= 1) return low ? pass : mute;
      if (f <= 0) return low ? mute : pass;
      al = sn / (2 * r);
      double b = low ? (1 - c) / 2 : (1 + c) / 2;
      return scaled(b, low ? 2 * b : -2 * b, b, 1 + al, -2 * c, 1 - al);
    }
    case WA_LOWSHELF: case WA_HIGHSHELF: {
      int low = kind == WA_LOWSHELF;
      if (f >= 1 || f <= 0) return (f >= 1) == low ? (Biquad){A * A, 0, 0, 0, 0} : pass;
      double g = 2 * sqrt(A) * .5 * sn * sqrt(2), up = A + 1, down = A - 1, s = low ? 1 : -1;
      return scaled(A * (up - s * down * c + g), s * 2 * A * (down - s * up * c), A * (up - s * down * c - g),
                    up + s * down * c + g, -s * 2 * (down + s * up * c), up + s * down * c - g);
    }
    default: break;
  }
  q = q > 0 ? q : 0;
  if (f <= 0 || f >= 1) return kind == WA_BANDPASS ? mute : pass;
  if (q <= 0) return kind == WA_PEAKING ? (Biquad){A * A, 0, 0, 0, 0} : kind == WA_NOTCH ? mute : kind == WA_ALLPASS ? (Biquad){-1, 0, 0, 0, 0} : pass;
  al = sn / (2 * q);
  switch (kind) {
    case WA_BANDPASS: return scaled(al, 0, -al, 1 + al, -2 * c, 1 - al);
    case WA_PEAKING: return scaled(1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
    case WA_NOTCH: return scaled(1, -2 * c, 1, 1 + al, -2 * c, 1 - al);
    default: return scaled(1 - al, -2 * c, 1 + al, 1 + al, -2 * c, 1 - al);
  }
}
/* n filters. The two kinds that games sweep all the time are written to vectorize. */
static void designs(int kind, int n, const double *f, const double *restrict sn, const double *restrict c, const float *q, int q_varies, const float *db, int db_varies, double r, double A, Biquads *restrict k) {
#pragma STDC FP_CONTRACT ON
  int inside = !q_varies && (kind == WA_LOWPASS || (kind == WA_BANDPASS && q[0] > 0));
  for (int i = 0; i < n; i++) inside &= f[i] > 0 && f[i] < 1;
  if (inside) {
    const double half = kind == WA_LOWPASS ? .5 / r : .5 / q[0]; const int low = kind == WA_LOWPASS;
    for (int i = 0; i < n; i++) {
      double al = sn[i] * half, scale = 1 / (1 + al), b = low ? (1 - c[i]) * .5 : al;
      k->b0[i] = b * scale; k->b1[i] = low ? 2 * b * scale : 0; k->b2[i] = low ? b * scale : -b * scale;
      k->a1[i] = -2 * c[i] * scale; k->a2[i] = (1 - al) * scale;
    }
    return;
  }
  for (int i = 0; i < n; i++) {
    if (q_varies && kind <= WA_HIGHPASS) r = pow(10, q[i] / 20);
    if (db_varies) A = pow(10, db[i] / 40);
    Biquad z = design(kind, f[i], sn[i], c[i], q[q_varies ? i : 0], r, A);
    k->b0[i] = z.b0; k->b1[i] = z.b1; k->b2[i] = z.b2; k->a1[i] = z.a1; k->a2[i] = z.a2;
  }
}
/* Two samples at a time: the second output is written in terms of the outputs before the first. */
static void filter(const Biquad z, History *h, const float *x, float *y, int n) {
#pragma STDC FP_CONTRACT ON
  const D2 k1 = {-z.a1, z.a1 * z.a1 - z.a2}, k2 = {-z.a2, z.a1 * z.a2}, zero = {0};
  D2 in = {h->x2, h->x1}, out = {h->y2, h->y1};
  for (int i = 0; i < n; i += 4) {
    const F4 four = load(x + i);
    const D2 a = __builtin_convertvector(__builtin_shufflevector(four, four, 0, 1), D2), b = __builtin_convertvector(__builtin_shufflevector(four, four, 2, 3), D2);
    const D2 u = a * z.b0 + __builtin_shufflevector(in, a, 1, 2) * z.b1 + in * z.b2;
    const D2 v = b * z.b0 + __builtin_shufflevector(a, b, 1, 2) * z.b1 + a * z.b2;
    const D2 p = u - __builtin_shufflevector(zero, u, 0, 2) * z.a1 + k2 * out[0] + k1 * out[1];
    out = v - __builtin_shufflevector(zero, v, 0, 2) * z.a1 + k2 * p[0] + k1 * p[1];
    in = b;
    store(y + i, narrow(p, out));
  }
  *h = (History){in[1], in[0], out[1], out[0]};
}
/* The same in floats, four at a time, for filters that floats can hold: the
 * rounding of each sample rings on, longer the lower and sharper the filter. */
static int fits(const Biquad *z) { /* the ringing in dB: 1/w sqrt(Q/2w), as w^2 = 1 + a1 + a2 and w/Q = 1 - a2 near zero */
  const double w2 = 1 + z->a1 + z->a2, d = 1 - z->a2;
  return w2 > 0 && d > 0 && w2 * d > 1. / (300 * 300);
}
static void filter4(const Biquad z, History *h, const float *x, float *y) {
#pragma STDC FP_CONTRACT ON
  /* i1.. is what one output does to the next three. Each column is what one number, a new
   * input or one of the last two inputs and outputs, adds to the four outputs. */
  const double i1 = -z.a1, i2 = z.a1 * z.a1 - z.a2, i3 = -z.a1 * i2 - z.a2 * i1, p3 = -z.a1 * i3 - z.a2 * i2;
  const double c0 = z.b0, c1 = z.b1 + i1 * z.b0, c2 = z.b2 + i1 * z.b1 + i2 * z.b0, c3 = i1 * z.b2 + i2 * z.b1 + i3 * z.b0;
  const double d1 = z.b2 + i1 * z.b1, d2 = i1 * z.b2 + i2 * z.b1, d3 = i2 * z.b2 + i3 * z.b1;
  const F4 in0 = {(float)c0, (float)c1, (float)c2, (float)c3}, in1 = {0, (float)c0, (float)c1, (float)c2}, in2 = {0, 0, (float)c0, (float)c1}, in3 = {0, 0, 0, (float)c0};
  const F4 x1 = {(float)z.b1, (float)d1, (float)d2, (float)d3}, x2 = {(float)z.b2, (float)(i1 * z.b2), (float)(i2 * z.b2), (float)(i3 * z.b2)};
  const F4 y1 = {(float)i1, (float)i2, (float)i3, (float)p3}, y2 = {(float)-z.a2, (float)(-z.a2 * i1), (float)(-z.a2 * i2), (float)(-z.a2 * i3)};
  F4 last = {0, 0, (float)h->x2, (float)h->x1}, out = {0, 0, (float)h->y2, (float)h->y1};
  UNROLL for (int i = 0; i < N; i += 4) {
    const F4 in = load(x + i);
    out = in0 * in[0] + in1 * in[1] + in2 * in[2] + in3 * in[3] + x1 * last[3] + x2 * last[2] + y2 * out[2] + y1 * out[3];
    last = in; store(y + i, out);
  }
  *h = (History){last[3], last[2], out[3], out[2]};
}
/* The same while the filter drifts from one setting to another, a little every 4 samples. */
static void drift(const Biquads *k, int j, History *h, const float *x, float *y, int n) {
#pragma STDC FP_CONTRACT ON
  const Biquad a = {k->b0[j], k->b1[j], k->b2[j], k->a1[j], k->a2[j]}, b = {k->b0[j + 1], k->b1[j + 1], k->b2[j + 1], k->a1[j + 1], k->a2[j + 1]};
  const D2 a1 = {a.b0, a.b1}, a2 = {a.b2, a.a1}, a3 = {-a.a1, a.a1 * a.a1 - a.a2}, a4 = {-a.a2, a.a1 * a.a2};
  const D2 b1 = {b.b0, b.b1}, b2 = {b.b2, b.a1}, b3 = {-b.a1, b.a1 * b.a1 - b.a2}, b4 = {-b.a2, b.a1 * b.a2}, zero = {0};
  const double t = 1. / n, middle = 1.5 * t;
  D2 c1 = a1 + (b1 - a1) * middle, c2 = a2 + (b2 - a2) * middle, k1 = a3 + (b3 - a3) * middle, k2 = a4 + (b4 - a4) * middle;
  const D2 s1 = (b1 - a1) * (4 * t), s2 = (b2 - a2) * (4 * t), s3 = (b3 - a3) * (4 * t), s4 = (b4 - a4) * (4 * t);
  D2 in = {h->x2, h->x1}, out = {h->y2, h->y1};
  for (int i = 0; i < n; i += 4, c1 += s1, c2 += s2, k1 += s3, k2 += s4) {
    const F4 four = load(x + i);
    const D2 e = __builtin_convertvector(__builtin_shufflevector(four, four, 0, 1), D2), f = __builtin_convertvector(__builtin_shufflevector(four, four, 2, 3), D2);
    const D2 u = e * c1[0] + __builtin_shufflevector(in, e, 1, 2) * c1[1] + in * c2[0];
    const D2 v = f * c1[0] + __builtin_shufflevector(e, f, 1, 2) * c1[1] + e * c2[0];
    const D2 p = u - __builtin_shufflevector(zero, u, 0, 2) * c2[1] + k2 * out[0] + k1 * out[1];
    out = v - __builtin_shufflevector(zero, v, 0, 2) * c2[1] + k2 * p[0] + k1 * p[1];
    in = f;
    store(y + i, narrow(p, out));
  }
  *h = (History){in[1], in[0], out[1], out[0]};
}
/* The same while the filter slides from k's entry j to the next. */
static void slide(const Biquads *k, int j, History *h, const float *x, float *y, int n) {
#pragma STDC FP_CONTRACT ON
  const double t = 1. / n; const D2 first = {0, 1};
#define GLIDE(c) D2 c = k->c[j] + first * ((k->c[j + 1] - k->c[j]) * t); const D2 c##_step = (D2){1, 1} * ((k->c[j + 1] - k->c[j]) * 2 * t)
  GLIDE(b0); GLIDE(b1); GLIDE(b2); GLIDE(a1); GLIDE(a2);
#undef GLIDE
  D2 in = {h->x2, h->x1}; double y1 = h->y1, y2 = h->y2;
  for (int i = 0; i < n; i += 2) {
    const D2 a = __builtin_convertvector(load2(x + i), D2), u = a * b0 + __builtin_shufflevector(in, a, 1, 2) * b1 + in * b2;
    y2 = u[0] - a2[0] * y2 - a1[0] * y1; y1 = u[1] - a2[1] * y1 - a1[1] * y2;
    store2(y + i, __builtin_convertvector((D2){y2, y1}, F2));
    in = a; b0 += b0_step; b1 += b1_step; b2 += b2_step; a1 += a1_step; a2 += a2_step;
  }
  *h = (History){in[1], in[0], y1, y2};
}
/* Whether v, one quantum of it, is as good as straight lines between points `step` apart. */
static int smooth(const float *v, int step) {
  float worst = 0;
  for (int i = 0; i < N; i += step) {
    const float a = v[i], b = i + step < N ? v[i + step] : 2 * v[N - 1] - v[N - 2], rise = (b - a) / (float)step;
    F4 line = a + (F4){0, 1, 2, 3} * rise, off = {0};
    UNROLL for (int j = i; j < i + step; j += 4, line += 4 * rise) off = __builtin_elementwise_max(off, __builtin_elementwise_abs(load(v + j) - line));
    worst = fmaxf(worst, __builtin_reduce_max(off) - 1e-5f * a);
  }
  return worst <= 0;
}
NODE void biquad(Wa *w, Node *n, const float *in[2]) {
  float v[4][N], ends[2]; int varies[4], any = 0;
  /* A slow oscillator on the cutoff needs a filter for each end of the block only. */
  const int line = glides(w, n, 0, ends) && constant(w, &n->param[1]) && constant(w, &n->param[2]) && constant(w, &n->param[3]) && ends[0] > 0 && ends[1] > 0 && fabsf(ends[1] - ends[0]) < .003f * ends[0];
  if (line) { any = varies[0] = 1; v[0][0] = ends[0]; v[0][1] = ends[1]; for (int i = 1; i < 4; i++) varies[i] = samples(w, n, i, v[i]); }
  else for (int i = 0; i < 4; i++) any |= varies[i] = samples(w, n, i, v[i]);
  History *h = n->u.eq.h;
  if (n->silent) { /* let it ring until nothing audible is left */
    double most = 0;
    for (int c = 0; c < n->channels; c++) most = fmax(most, fmax(fmax(fabs(h[c].x1), fabs(h[c].x2)), fmax(fabs(h[c].y1), fabs(h[c].y2))));
    if (most < 1e-9) { memset(h, 0, sizeof n->u.eq.h); return; }
    n->silent = 0;
  }
  const int kind = n->kind, channels = n->channels;
  int step = !any || line ? N : varies[1] || varies[2] || varies[3] ? 1 : smooth(v[0], 32) ? 32 : smooth(v[0], 8) ? 8 : 1;
  if (!any && n->u.eq.ready && v[0][0] == n->u.eq.f && v[1][0] == n->u.eq.detune && v[2][0] == n->u.eq.q && v[3][0] == n->u.eq.gain) {
    for (int c = 0; c < channels; c++) if (fits(&n->u.eq.now)) filter4(n->u.eq.now, &h[c], in[c], n->out[c]); else filter(n->u.eq.now, &h[c], in[c], n->out[c], N);
  } else {
    double f[N], angle[N], s[N], c[N]; Biquads k;
    int count = step == 1 ? N : any ? N / step + 1 : 1;
    for (int i = 0; i < count; i++) f[i] = (line ? ends[i] : varies[0] ? i * step < N ? v[0][i * step] : 2 * v[0][N - 1] - v[0][N - 2] : v[0][0]) * (1. / NYQUIST);
    if (varies[1] || v[1][0] != 0) for (int i = 0; i < count; i++) f[i] *= exp2(v[1][varies[1] ? i : 0] / 1200);
    int inside = 1;
    for (int i = 0; i < count; i++) { inside &= f[i] > 0 && f[i] < 1; f[i] = f[i] < 0 ? 0 : f[i] > 1 ? 1 : f[i]; }
    if (any && step > 1 && !inside) { step = 1; count = N; for (int i = 0; i < N; i++) { f[i] = (line ? ends[0] + (ends[1] - ends[0]) * (float)i / N : v[0][i]) * (1. / NYQUIST) * (v[1][0] != 0 ? exp2(v[1][0] / 1200) : 1); f[i] = f[i] < 0 ? 0 : f[i] > 1 ? 1 : f[i]; } }
    for (int i = 0; i < count; i++) angle[i] = PI * f[i];
    sin_cos(count, angle, s, c);
    n->u.eq.ready = !any;
    n->u.eq.f = v[0][0]; n->u.eq.detune = v[1][0]; n->u.eq.q = v[2][0]; n->u.eq.gain = v[3][0];
    if (v[2][0] != n->u.eq.last_q || !n->u.eq.r) { n->u.eq.last_q = v[2][0]; n->u.eq.r = pow(10, v[2][0] / 20); }
    if (v[3][0] != n->u.eq.last_gain || !n->u.eq.A) { n->u.eq.last_gain = v[3][0]; n->u.eq.A = pow(10, v[3][0] / 40); }
    if (any) designs(kind, count, f, s, c, v[2], varies[2], v[3], varies[3], n->u.eq.r, n->u.eq.A, &k);
    else n->u.eq.now = design(kind, f[0], s[0], c[0], v[2][0], n->u.eq.r, n->u.eq.A);
    for (int ch = 0; ch < channels; ch++) {
      const float *x = in[ch]; float *y = n->out[ch];
      if (!any) filter(n->u.eq.now, &h[ch], x, y, N);
      else if (step == N) drift(&k, 0, &h[ch], x, y, N);
      else if (step > 1) for (int i = 0; i < N; i += step) slide(&k, i / step, &h[ch], x + i, y + i, step);
      else {
#pragma STDC FP_CONTRACT ON
        double x1 = h[ch].x1, x2 = h[ch].x2, y1 = h[ch].y1, y2 = h[ch].y2;
        for (int i = 0; i < N; i++) {
          double a = x[i], b = k.b0[i] * a + (k.b1[i] * x1 + k.b2[i] * x2) - k.a2[i] * y2 - k.a1[i] * y1;
          x2 = x1; x1 = a; y2 = y1; y1 = b; y[i] = (float)b;
        }
        h[ch] = (History){x1, x2, y1, y2};
      }
    }
  }
  for (int c = 0; c < channels; c++) if (!isfinite(h[c].y1)) h[c] = (History){0};
}

NODE void delay(Wa *w, Node *n, const float *in[2]) {
  float v[N]; int varies = samples(w, n, 0, v);
  Line *l = n->u.line;
  const unsigned size = l->size;
  if (n->silent) {
    if (l->quiet >= size) return;
    l->quiet += N;
    n->silent = 0;
  } else l->quiet = 0;
  float *d[2] = {l->data, l->data + size};
  for (int c = 0; c < 2; c++) {
    const float *x = in[c];
    unsigned first = size - l->at < N ? size - l->at : N;
    memcpy(d[c] + l->at, x, first * sizeof *x); memcpy(d[c], x + first, (N - first) * sizeof *x);
  }
  for (int c = 0; c < n->channels; c++) {
    for (int i = 0; i < N; ) { /* the place is in floats: Chrome's rounding here is larger than all its others */
      float place = (float)(l->at + (unsigned)(varies ? i : 0)) + ((float)size - v[varies ? i : 0] * (float)WA_RATE);
      if (place >= (float)size) place -= (float)size;
      unsigned at = (unsigned)place; const float part = place - (float)at, *x;
      if (!varies) at += (unsigned)i;
      if (at >= size) at -= size;
      int run = varies || at + 1 >= size ? 1 : size - 1 - at < (unsigned)(N - i) ? (int)(size - 1 - at) : N - i;
      x = d[c] + at;
      if (run == 1) n->out[c][i] = (1 - part) * x[0] + part * d[c][at + 1 < size ? at + 1 : 0];
      else for (int k = 0; k < run; k++) n->out[c][i + k] = (1 - part) * x[k] + part * x[k + 1];
      i += run;
    }
  }
  l->at = (l->at + N) % size;
}

static void pan_gains(float pan, int mono, float *l, float *r) {
  double angle = (mono ? pan * .5 + .5 : pan <= 0 ? pan + 1. : pan) * PI / 2;
  *l = (float)cos(angle); *r = (float)sin(angle);
}
/* A mono sound is shared out at equal power. In stereo the far side folds into the near one. */
NODE void panner(Wa *w, Node *n, const float *in[2]) {
  float v[N]; int varies = samples(w, n, 0, v), mono = n->channels == 1;
  if (n->silent) return;
  const float *a = in[0], *b = in[1]; float *l = n->out[0], *r = n->out[1];
  if (varies) {
    for (int i = 0; i < N; i++) {
      float gl, gr, x = a[i], y = b[i];
      pan_gains(v[i], mono, &gl, &gr);
      if (mono) { l[i] = x * gl; r[i] = x * gr; }
      else if (v[i] <= 0) { l[i] = x + y * gl; r[i] = y * gr; }
      else { l[i] = x * gl; r[i] = y + x * gr; }
    }
    n->u.pan.l = n->u.pan.r = 0;
    return;
  }
  if (v[0] != n->u.pan.at || mono != n->u.pan.mono || (n->u.pan.l == 0 && n->u.pan.r == 0)) { pan_gains(v[0], mono, &n->u.pan.l, &n->u.pan.r); n->u.pan.at = v[0]; n->u.pan.mono = mono; }
  const float gl = n->u.pan.l, gr = n->u.pan.r;
  if (mono) UNROLL for (int i = 0; i < N; i += 4) { const F4 x = load(a + i); store(l + i, x * gl); store(r + i, x * gr); }
  else if (v[0] > 0) UNROLL for (int i = 0; i < N; i += 4) { const F4 x = load(a + i), y = load(b + i); store(l + i, x * gl); store(r + i, y + x * gr); }
  else UNROLL for (int i = 0; i < N; i += 4) { const F4 x = load(a + i), y = load(b + i); store(l + i, x + y * gl); store(r + i, y * gr); }
}

NODE void gain(Wa *w, Node *n, const View *in) {
#pragma STDC FP_CONTRACT ON
  float ends[2]; Run r;
  Param *p = &n->param[0];
  if (running(w, p, &r)) {
    atomic_store_explicit(&w->seen[n - w->node][0], p->value, memory_order_relaxed);
    if (n->silent) return;
    for (int c = 0; c < n->channels; c++) {
      const float *x = in->x[c], g = in->g[c]; float *y = n->out[c];
      F4 four = r.four * g; const F4 step = r.grows ? r.step : r.step * g, target = ALL(r.target * g);
      if (!r.grows) UNROLL for (int i = 0; i < N; i += 4, four += step) store(y + i, load(x + i) * four);
      else if (!r.target) UNROLL for (int i = 0; i < N; i += 4, four *= step) store(y + i, load(x + i) * four);
      else UNROLL for (int i = 0; i < N; i += 4, four *= step) store(y + i, load(x + i) * (target + four));
    }
    return;
  }
  if (!n->silent && glides(w, n, 0, ends)) {
    for (int c = 0; c < n->channels; c++) {
      const float *x = in->x[c], g = in->g[c], d = (ends[1] - ends[0]) / N * g;
      F4 v = ends[0] * g + (F4){0, 1, 2, 3} * d;
      UNROLL for (int i = 0; i < N; i += 4, v += 4 * d) store(n->out[c] + i, load(x + i) * v);
    }
    return;
  }
  float v[N]; int varies = samples(w, n, 0, v);
  if (n->silent) return;
  for (int c = 0; c < n->channels; c++) {
    const float *x = in->x[c], g = in->g[c]; float *y = n->out[c];
    if (varies) UNROLL for (int i = 0; i < N; i += 4) store(y + i, load(x + i) * load(v + i) * g);
    else scale(y, x, v[0] * g);
  }
}

/* The compressor: a detector follows how much a soft knee would turn each peak
 * down, the gain chases it (slower on release), and the sound is 6 ms late so
 * that the gain is already moving when a peak arrives. */
static float knee(const Squash *s, float x, float k) { return x < s->linear_threshold ? x : s->linear_threshold + (1 - expf(-k * (x - s->linear_threshold))) / k; }
static void curve(Squash *s, float threshold, float width, float ratio) {
  s->threshold = threshold; s->knee = width; s->ratio = ratio;
  s->linear_threshold = powf(10, .05f * threshold); s->slope = 1 / ratio;
  s->knee_end_db = threshold + width; s->knee_end = powf(10, .05f * s->knee_end_db);
  float x = s->knee_end, low = .1f, high = 10000, k = 5;
  for (int i = 0; i < 15; i++) {
    float slope = 1;
    if (x >= s->linear_threshold) {
      float x2 = x * 1.001f;
      slope = (20 * log10f(knee(s, x2, k)) - 20 * log10f(knee(s, x, k))) / (20 * log10f(x2) - 20 * log10f(x));
    }
    if (slope < s->slope) high = k; else low = k;
    k = sqrtf(low * high);
  }
  s->k = k; s->knee_end_out_db = 20 * log10f(knee(s, s->knee_end, k));
  float full = 1 < s->knee_end ? knee(s, 1, k) : powf(10, .05f * (s->knee_end_out_db + s->slope * (0 - s->knee_end_db)));
  s->makeup = powf(1 / full, .6f);
}
/* 2^x for x below 127 */
static F4 power2(F4 x) {
#pragma STDC FP_CONTRACT ON
  x = __builtin_elementwise_max(x, ALL(-126));
  I4 whole = __builtin_convertvector(x, I4); whole += (I4)(__builtin_convertvector(whole, F4) > x); /* rounds down */
  F4 f = x - __builtin_convertvector(whole, F4);
  F4 y = 0.9999997712f + f * (0.6931567556f + f * (0.240131774f + f * (0.05587644074f + f * (0.008940629898f + f * (0.001894387265f)))));
  return (F4)((I4)y + (whole << 23));
}
static F4 natural_log(F4 x) { /* to 1 part in 100,000 */
#pragma STDC FP_CONTRACT ON
  const I4 bits = (I4)x, whole = (bits >> 23) - 127;
  const F4 m = (F4)((bits & 0x7fffff) | 0x3f800000) - 1;
  return __builtin_convertvector(whole, F4) * .693147181f + (9.9495208e-06f + m * (0.99923592f + m * (-0.49023275f + m * (0.28527637f + m * (-0.13158457f + m * (0.030449658f))))));
}
static float half_sine(float x) { /* sin(pi/2 x), 0..1 */
  float y = x * x;
  return x * (1.57079633f + y * (-.645964098f + y * (.0796926262f + y * (-.00468175414f + y * (.000160441185f + y * -3.59884323e-6f)))));
}
static float turned(const Squash *s, float peak) {
  if (peak < s->linear_threshold || peak <= .0001f) return 1;
  return (peak < s->knee_end ? knee(s, peak, s->k) : powf(10, .05f * (s->knee_end_out_db + s->slope * (20 * log10f(peak) - s->knee_end_db)))) / peak;
}
NODE void compressor(Wa *w, Node *n, const float *in[2]) {
  Squash *s = n->u.squash;
  float p[5];
  for (int i = 0; i < 5; i++) p[i] = once(w, n, i);
  if (n->silent) { /* rest once the last sound is out and the gain has recovered */
    if (s->quiet > WA_RATE && s->average > .999f) return;
    n->silent = 0;
    s->quiet += N;
  } else s->quiet = 0;
  n->channels = 2;
  const float settle = .0025f * WA_RATE, slowest = s->slowest ? s->slowest : (s->slowest = powf(10, .05f * 2 / settle) - 1);
  if (p[0] != s->threshold || p[1] != s->knee || p[2] != s->ratio || !s->makeup) curve(s, p[0], p[1], p[2]);
  const float attack = fmaxf(.001f, p[3]) * WA_RATE, release = p[4] * WA_RATE;
  /* A quartic through the release times wanted at -12, -8, -4 and 0 dB. */
  const float y1 = release * .09f, y2 = release * .16f, y3 = release * .42f, y4 = release * .98f;
  const float a = .9999999999999998f * y1 + 1.8432219684323923e-16f * y2 - 1.9373394351676423e-16f * y3 + 8.824516011816245e-18f * y4;
  const float b = -1.5788320352845888f * y1 + 2.3305837032074286f * y2 - .9141194204840429f * y3 + .1623677525612032f * y4;
  const float c = .5334142869106424f * y1 - 1.272736789213631f * y2 + .9258856042207512f * y3 - .18656310191776226f * y4;
  const float d = .08783463138207234f * y1 - .1694162967925622f * y2 + .08588057951595272f * y3 - .00429891410546283f * y4;
  const float e = -.042416883008123074f * y1 + .1115693827987602f * y2 - .09764676325265872f * y3 + .028494263462021576f * y4;
  float average = s->average, g = s->gain;
  for (int i = 0; i < N; i += 32) {
    if (!isfinite(average)) average = 1;
    float want = asinf(average) / (float)(PI / 2), rate;
    int releasing = want > g;
    float gap = want == 0 ? (releasing ? -1 : 1) : 20 * log10f(g / want);
    if (releasing) {
      s->worst_attack = -1;
      if (!isfinite(gap)) gap = -1;
      float x = .25f * (clampf(gap, -12, 0) + 12), x2 = x * x;
      rate = powf(10, .05f * (5 / (a + b * x + c * x2 + d * x2 * x + e * x2 * x2)));
    } else {
      if (!isfinite(gap)) gap = 1;
      if (s->worst_attack == -1 || s->worst_attack < gap) s->worst_attack = gap;
      rate = 1 - powf(.25f / fmaxf(.5f, s->worst_attack), 1 / attack);
    }
    /* What each sample asks for, then how the detector follows, then the gain. */
    float peak[32], turn[32]; F4 top = {0};
    for (int j = 0; j < 32; j += 4) {
      const F4 a = load(in[0] + i + j), b = load(in[1] + i + j), m = __builtin_elementwise_max(__builtin_elementwise_abs(a), __builtin_elementwise_abs(b));
      store(s->delay[0] + s->write + j, a); store(s->delay[1] + s->write + j, b); store(peak + j, m);
      top = __builtin_elementwise_max(top, m);
    }
    const float highest = __builtin_reduce_max(top), low = s->linear_threshold;
    if (!(highest >= low)) for (int j = 0; j < 32; j++) { /* until its steps are too small to change a float, as in Chrome */
      const float next = average + (1 - average) * slowest;
      if (next == average) break;
      average = next;
    }
    else {
      float up[32];
      if (highest < s->knee_end && low > .0001f) UNROLL for (int j = 0; j < 32; j += 4) {
        const F4 x = load(peak + j), y = (low + (1 - power2((x - low) * (s->k * -1.44269504f))) * (1 / s->k)) / x; const I4 under = x < low;
        store(turn + j, (F4)(((I4)ALL(1) & under) | ((I4)y & ~under)));
      } else for (int j = 0; j < 32; j++) turn[j] = turned(s, peak[j]);
      /* The further down it was asked to go, the faster it recovers: 10^(-log10(turn) / settle) - 1. */
      F4 least = ALL(1);
      for (int j = 0; j < 32; j += 4) least = __builtin_elementwise_min(least, load(turn + j));
      if (__builtin_reduce_min(least) < .794328f) UNROLL for (int j = 0; j < 32; j += 4) { const F4 t = natural_log(load(turn + j)) * (-1 / settle); store(up + j, t * (1 + t * (.5f + t * (1.f / 6)))); }
      for (int j = 0; j < 32; j++) {
        const float gap2 = turn[j] - average;
        average = gap2 <= 0 ? turn[j] : average + gap2 * (turn[j] < .794328f ? up[j] : slowest);
      }
      average = fminf(1, average);
    }
    /* The gain nears `want` by the same share of what is left each sample, or grows by the same factor. */
    const float share = rate < 1 ? 1 - rate : rate, two = share * share, base = rate < 1 ? want : 0, scale = rate < 1 ? g - want : g;
    F4 part = scale * (F4){share, two, two * share, two * two}, gains = {0};
    UNROLL for (int j = 0; j < 32; j += 4, part *= two * two) {
      gains = __builtin_elementwise_min(base + part, ALL(1));
      const F4 y = gains * gains;
      const F4 total = s->makeup * (gains * (1.57079633f + y * (-.645964098f + y * (.0796926262f + y * (-.00468175414f + y * (.000160441185f + y * -3.59884323e-6f))))));
      store(n->out[0] + i + j, load(s->delay[0] + s->read + j) * total);
      store(n->out[1] + i + j, load(s->delay[1] + s->read + j) * total);
    }
    g = gains[3];
    s->read = (s->read + 32) & PRE_MASK; s->write = (s->write + 32) & PRE_MASK;
  }
  s->average = average; s->gain = g;
  atomic_store_explicit(&w->reduction[n - w->node], 20 * log10f(half_sine(g)), memory_order_relaxed);
}

/* ---- Sources ---- */
/* The frame a time falls on, forgiving rounding below 1/1024 of a frame. */
static double frame_at(double t, double rate, double (*how)(double)) { return how(round(t * rate * 1024) / 1024); }
/* A node ends once and is freed once before its slot is used again, so the queue cannot overflow. */
static void note(Wa *w, const Node *n, int freed) {
  uint32_t at = atomic_load_explicit(&w->noted, memory_order_relaxed);
  w->note[at % NOTES] = (Note){(uint16_t)(n - w->node), (uint8_t)freed};
  atomic_store_explicit(&w->noted, at + 1, memory_order_release);
}
static void finish(Wa *w, Node *n) { n->state = DONE; note(w, n, 0); }
/* Finds the part [*from, *to) of this quantum that sounds, and how far the true
 * start lies before the first frame (a hair after it, if negative). Everything else in out is zeroed. */
static int schedule(Wa *w, Node *n, int *from, int *to, double *early) {
  *from = 0; *to = N; *early = 0; n->silent = 1;
  if (n->state != SCHEDULED && n->state != PLAYING) return 0;
  double begin = n->first, end = n->end, now = (double)w->frame;
  if (end <= now) { finish(w, n); return 0; }
  if (begin >= now + N) return 0;
  if (n->state == SCHEDULED) { n->state = PLAYING; *early = begin - n->start * WA_RATE; }
  if (begin > now) *from = (int)(begin - now);
  if (end < now + N) { *to = (int)(end - now); finish(w, n); }
  if (*from > 0 || *to < N) memset(n->out, 0, sizeof n->out);
  n->silent = 0;
  return *from < *to;
}
static F4 pair(const float *a, const float *b) { return __builtin_shufflevector(load2(a), load2(b), 0, 1, 2, 3); }
/* Reads x at `at` and every `rate` after it, between samples in a straight line. */
static void stretch(float *out, const float *x, double at, double rate, int n) {
#pragma STDC FP_CONTRACT ON
  /* The place in 32.32 fixed point: whole samples above, the share of the next one below. */
  const uint64_t step = (uint64_t)(rate * 0x1p32); uint64_t p = (uint64_t)(at * 0x1p32);
  U4 share = {(uint32_t)p, (uint32_t)(p + step), (uint32_t)(p + 2 * step), (uint32_t)(p + 3 * step)};
  int i = 0;
#ifdef __aarch64__
  if (step >> 33 == 0) { /* below double speed, four neighbours are within eight samples: one load and two table lookups */
    const uint32x4_t by_four = vdupq_n_u32(0x04040404), bytes = vdupq_n_u32(0x03020100), ahead = {0, (uint32_t)(step >> 3), (uint32_t)(step >> 2), (uint32_t)(3 * step >> 3)}; /* 3.29 */
    const uint64_t four = 4 * step;
    for (; i < n; i += 4, p += four) {
      const float *at_p = x + (p >> 32);
      const uint32x4_t place = vaddq_u32(vdupq_n_u32((uint32_t)p >> 3), ahead), pick = vmlaq_u32(bytes, vshrq_n_u32(place, 29), by_four);
      const uint8x16_t low = (uint8x16_t)vld1q_f32(at_p), mid = (uint8x16_t)vld1q_f32(at_p + 4);
      const uint8x16x2_t eight = {{low, mid}};
      const F4 here = (F4)vqtbl2q_u8(eight, (uint8x16_t)pick), next = (F4)vqtbl2q_u8(eight, (uint8x16_t)vaddq_u32(pick, by_four));
      store(out + i, here + (next - here) * fraction((U4)vshlq_n_u32(place, 3)));
    }
  }
#endif
  for (; i < n; i += 4) {
    const uint64_t p1 = p + step, p2 = p1 + step, p3 = p2 + step;
    const F4 a = pair(x + (p >> 32), x + (p1 >> 32)), b = pair(x + (p2 >> 32), x + (p3 >> 32));
    const F4 here = __builtin_shufflevector(a, b, 0, 2, 4, 6), next = __builtin_shufflevector(a, b, 1, 3, 5, 7);
    store(out + i, here + (next - here) * fraction(share));
    p = p3 + step; share += (uint32_t)(4 * step);
  }
}
NODE void source(Wa *w, Node *n) {
  if (n->cruise && n->state == PLAYING && n->end >= (double)(w->frame + N) && n->position + N * n->cruise < n->clear && constant(w, &n->param[WA_SOURCE_RATE]) && constant(w, &n->param[WA_SOURCE_DETUNE])
      && n->param[WA_SOURCE_RATE].value == n->speed && n->param[WA_SOURCE_DETUNE].value == n->detune) {
    const float *x = n->buffer->data, *y = n->buffer->data + (n->channels > 1 ? n->buffer->frames : 0);
    n->silent = 0;
    if (n->cruise == 1 && n->position == floor(n->position)) { n->view.x[0] = x + (unsigned)n->position; n->view.x[1] = y + (unsigned)n->position; }
    else for (int c = 0; c < n->channels; c++) stretch(n->out[c], c ? y : x, n->position, n->cruise, N);
    n->position += N * n->cruise;
    return;
  }
  n->cruise = 0;
  float speed = once(w, n, WA_SOURCE_RATE), detune = once(w, n, WA_SOURCE_DETUNE);
  int i, end; double early;
  const WaBuffer *b = n->buffer;
  n->channels = b ? (uint8_t)b->channels : 1;
  int fresh = n->state == SCHEDULED;
  if (!schedule(w, n, &i, &end, &early)) return;
  if (!b || !b->frames) { if (n->state == PLAYING) finish(w, n); n->silent = 1; return; }
  double rate = (double)b->rate / WA_RATE * speed;
  if (detune) rate *= exp2(detune / 1200.);
  rate = !(rate >= 0) ? isnan(rate) ? 1 : 0 : rate > 1024 ? 1024 : rate;
  const double length = b->frames;
  /* At the natural speed Chrome keeps to whole samples, so nothing is interpolated. */
  const int exact = rate == 1;
  const double begin = exact ? frame_at(n->offset, b->rate, round) : n->offset * b->rate;
  double last = !n->grain ? length : fmin(length, begin + (exact ? frame_at(n->duration, b->rate, round) : n->duration * b->rate)), span = last, home = 0;
  if (n->loop && (n->loop_start || n->loop_end) && n->loop_start >= 0 && n->loop_end > 0 && n->loop_start < n->loop_end) {
    home = n->loop_start * b->rate;
    last = fmin(n->loop_end * b->rate, last); span = last - home;
  }
  if (fresh) n->position = begin;
  double at = n->position + (early > 0 ? early * rate : 0);
  if (n->loop && at >= last) at = fmin(home, length - 1);
  if (rate > span) { n->silent = 1; return; }
  const float *x = b->data, *y = b->data + (b->channels > 1 ? b->frames : 0); int stereo = b->channels > 1;
  int rest = N, smoothly = 0;
  while (i < end) {
    /* Most samples are nowhere near an end, and need no checks. */
    double clear = fmin(last, length - 8) - 1 - at;
    int quick = clear <= 0 ? 0 : rate * (end - i) < clear ? end - i : (int)(clear / rate);
    if (exact && quick == N && at == floor(at)) {
      for (unsigned c = 0; c < 2; c++) n->view.x[c] = (c ? y : x) + (unsigned)at;
      i += quick; at += quick; smoothly = 1;
    } else if (exact && quick && at == floor(at)) {
      memcpy(n->out[0] + i, x + (unsigned)at, (size_t)quick * sizeof *x);
      if (stereo) memcpy(n->out[1] + i, y + (unsigned)at, (size_t)quick * sizeof *y);
      i += quick; at += quick;
    } else if (rate < 1e6 && quick >= 4) {
      const int run = quick & ~3;
      for (unsigned c = 0; c < b->channels; c++) stretch(n->out[c] + i, c ? y : x, at, rate, run);
      i += run;
      if ((float)rate == rate) { at += run * rate; smoothly = run == N; } else for (int k = 0; k < run; k++) at += rate; /* added up as Chrome does: the last bit can decide where a sound ends */
    } else for (int stop = i + quick; i < stop; i++, at += rate) {
      unsigned p = (unsigned)at; double f = at - p;
      n->out[0][i] = (float)((1 - f) * x[p] + f * x[p + 1]);
      if (stereo) n->out[1][i] = (float)((1 - f) * y[p] + f * y[p + 1]);
    }
    if (i == end) break;
    unsigned p = (unsigned)at, q = p + 1; double f = at - p, x0, x1, y0, y1;
    if (n->loop && q >= last) q = (unsigned)(at + 1 - span); else if (q >= b->frames) q = p;
    if (p >= b->frames || q >= b->frames) { rest = i; break; }
    x0 = x[p]; x1 = x[q]; y0 = y[p]; y1 = y[q];
    if (p == q && p) { x1 = 2 * x0 - x[p - 1]; y1 = 2 * y0 - y[p - 1]; } /* carry the last slope on */
    n->out[0][i] = (float)((1 - f) * x0 + f * x1);
    if (stereo) n->out[1][i] = (float)((1 - f) * y0 + f * y1);
    at += rate; i++;
    if (at >= last) {
      at -= span;
      if (!n->loop) { if (n->state == PLAYING) finish(w, n); rest = i; break; }
    }
  }
  for (unsigned c = 0; c < b->channels && rest < end; c++) memset(n->out[c] + rest, 0, (size_t)(end - rest) * sizeof(float));
  n->position = at;
  if (smoothly && n->state == PLAYING) { n->cruise = rate; n->clear = fmin(last, length - 8) - 1; n->speed = n->param[WA_SOURCE_RATE].value; n->detune = n->param[WA_SOURCE_DETUNE].value; }
}

static unsigned partials(int row) { return (unsigned)(powf(2, -(float)(row * 400) / 1200) * (TABLE / 2)); }
/* Each row is a third of an octave shorter of harmonics than the one before. */
static Waves *make_waves(int shape) {
  Waves *t = calloc(1, sizeof *t + (size_t)ROWS * (TABLE + 1) * sizeof(float));
  double *sum = calloc(TABLE, sizeof *sum), *sine = malloc(TABLE * sizeof *sine);
  if (!t || !sum || !sine) { free(t); free(sum); free(sine); return NULL; }
  for (int i = 0; i < TABLE; i++) sine[i] = sin(2 * PI * i / TABLE);
  unsigned have = 0;
  for (int row = ROWS - 1; row >= 0; row--) {
    unsigned most = partials(row);
    if (most > TABLE / 2 - 1) most = TABLE / 2 - 1;
    for (unsigned n = have + 1; n <= most; n++) {
      double f = 2 / (n * PI), b = 0;
      if (shape == WA_SINE) b = n == 1;
      else if (shape == WA_SQUARE) b = n & 1 ? 2 * f : 0;
      else if (shape == WA_SAWTOOTH) b = n & 1 ? f : -f;
      else if (n & 1) b = 2 * f * f * ((n - 1) >> 1 & 1 ? -1 : 1);
      if (b != 0) for (unsigned i = 0; i < TABLE; i++) sum[i] += b * sine[(n * i) & (TABLE - 1)];
    }
    have = most;
    t->rows[row] = t->data + row * (TABLE + 1);
    for (int i = 0; i <= TABLE; i++) t->rows[row][i] = (float)sum[i & (TABLE - 1)];
  }
  float peak = 0;
  for (int i = 0; i < TABLE; i++) peak = fmaxf(peak, fabsf(t->rows[0][i]));
  for (int i = 0; i < ROWS * (TABLE + 1); i++) t->data[i] /= peak;
  free(sum); free(sine);
  return t;
}
static float pick(const Waves *t, float hz, const float **more, const float **less) {
  float ratio = hz ? fabsf(hz) / ((float)NYQUIST / (TABLE / 2)) : .5f;
  float at = clampf(1 + log2f(ratio) * 3, 0, ROWS - 1);
  int row = (int)at;
  *more = t->rows[row]; *less = t->rows[row < ROWS - 1 ? row + 1 : row];
  return at - (float)row;
}
/* sin(2 pi x / 2^32), all but exact: x (1 - 4x^2), which has the right zeros, times a short series. */
static F4 sine(I4 phase) {
#pragma STDC FP_CONTRACT ON
  const F4 x = __builtin_convertvector(phase, F4) * 0x1p-32f, y = x * x;
  return (x - x * y * 4) * (6.28318527f + y * (-16.20895517f + y * (16.76916879f + y * (-9.624304527f + y * (3.51466099f + y * (-0.7949751519f))))));
}
/* A block of a steady sine: turns a point round the circle; done afresh each quantum, so no error builds up. */
static void circle(const Node *n, double at, float *out, int count) {
#pragma STDC FP_CONTRACT ON
  const float js = n->u.turn.js, jc = n->u.turn.jc; const uint32_t quarter = 1u << 30;
  const U4 phase = (U4){0} + (uint32_t)(int64_t)(at * 0x1p20) + (U4){0, 1, 2, 3} * n->u.turn.step;
  F4 up = sine((I4)phase), across = sine((I4)(phase + quarter));
  UNROLL for (int i = 0; i < count; i += 4) {
    store(out + i, up);
    const F4 next = up * jc + across * js;
    across = across * jc - up * js; up = next;
  }
}
NODE void oscillator(Wa *w, Node *n) {
  if (n->cruise && n->state == PLAYING && n->end >= (double)(w->frame + N) && constant(w, &n->param[0]) && constant(w, &n->param[1]) && n->param[0].value == n->speed && n->param[1].value == n->detune) {
    n->silent = 0;
    if (n->position >= TABLE) n->position -= floor(n->position / TABLE) * TABLE;
    circle(n, n->position, n->out[0], N);
    n->position += N * n->cruise;
    return;
  }
  n->cruise = 0;
  static const float SCALE = (float)TABLE / WA_RATE; /* in floats, or the pitch drifts from Chrome's */
  float hz[N], cents[N];
  int bend = samples(w, n, WA_OSC_FREQUENCY, hz), slide = samples(w, n, WA_OSC_DETUNE, cents), from, to;
  double early;
  n->channels = 1;
  if (!schedule(w, n, &from, &to, &early)) return;
  if (slide || cents[0] != 0) {
    const float base = hz[0];
    for (int i = 0; i < (slide || bend ? N : 1); i++) hz[i] = (bend ? hz[i] : base) * exp2f(cents[slide ? i : 0] / 1200);
    bend |= slide;
  }
  const Waves *t = atomic_load_explicit(&w->waves[n->kind], memory_order_acquire);
  if (!t) { n->silent = 1; return; }
  const float *more, *less; float mix = 0, f = clampf(hz[0], -NYQUIST, NYQUIST);
  /* A sine has one harmonic, so its rows are all alike below the top ones. */
  int steady = !bend || n->kind == WA_SINE;
  double at = n->position;
  /* Three habits of Chrome's when the pitch is automated: a start between frames
   * keeps phase 0, a start a hair after a frame waits for the next one, and the
   * pitches are read from the start of the block, not from where the sound starts. */
  if (early < 0) { n->out[0][from++] = 0; if (!bend) at += (1 + early) * f * SCALE; }
  else if (!bend) at += early * f * SCALE;
  at -= floor(at / TABLE) * TABLE;
  if (n->kind == WA_SINE && !bend && fabsf(f) < .2f && from == 0 && to == N) { /* as slow as a drifting wind: off a straight line by 2 millionths */
    n->line = 1;
    for (int i = 0; i < 2; i++, at += N * (double)(f * SCALE)) n->ends[i] = sinf((float)(at * (2 * PI / TABLE)));
    n->position = at - N * (double)(f * SCALE);
    return;
  }
  if (n->kind == WA_SINE && (bend || fabsf(f) < 15000)) {
    float part[N]; const int whole = from == 0 && to == N; float *out = whole ? n->out[0] : part;
    U4 phase = (U4){0} + (uint32_t)(int64_t)(at * 0x1p20);
    if (!bend) {
      const uint32_t step = (uint32_t)(int32_t)lrint((double)(f * SCALE) * 0x1p20);
      const F4 jump = sine((I4)((U4){0, 1u << 30} + 4 * step));
      n->u.turn.js = jump[0]; n->u.turn.jc = jump[1]; n->u.turn.step = step;
      circle(n, at, out, to - from);
      if (whole && f > 0 && n->state == PLAYING) { n->cruise = (double)(f * SCALE); n->speed = n->param[0].value; n->detune = n->param[1].value; }
      at += (to - from) * (double)(f * SCALE);
    } else {
      const U4 none = {0};
      for (int i = 0; i < to - from; i += 4) {
        const F4 pitch = __builtin_elementwise_max(__builtin_elementwise_min(load(hz + i), ALL(NYQUIST)), ALL(-NYQUIST));
        U4 step = (U4)__builtin_convertvector(pitch * (SCALE * 0x1p20f), I4);
        step += __builtin_shufflevector(none, step, 0, 4, 5, 6); step += __builtin_shufflevector(none, step, 0, 1, 4, 5);
        store(out + i, sine((I4)(phase + __builtin_shufflevector(none, step, 0, 4, 5, 6))));
        phase += step[3];
      }
      if (whole) at = phase[0] * 0x1p-20;
      else for (int i = 0; i < to - from; i++) at += clampf(hz[i], -NYQUIST, NYQUIST) * SCALE;
    }
    if (!whole) memcpy(n->out[0] + from, part, (size_t)(to - from) * sizeof(float));
    n->position = at;
    return;
  }
  mix = pick(t, steady && bend ? 440 : f, &more, &less);
  if (!bend) {
    const double step = f * SCALE, base = at + (step < 0 ? 128 * TABLE : 0); /* kept positive, so (int) rounds down */
    for (int i = from; i < to; i++) {
      double x = base + (i - from) * step;
      int whole = (int)x, p = whole & (TABLE - 1); float part = (float)(x - whole);
      float high = more[p] + (more[p + 1] - more[p]) * part;
      high += (less[p] + (less[p + 1] - less[p]) * part - high) * mix;
      n->out[0][i] = high;
    }
    at += (to - from) * step;
  } else for (int i = from; i < to; i++) {
    f = clampf(hz[i - from], -NYQUIST, NYQUIST);
    if (!steady) mix = pick(t, f, &more, &less);
    at -= floor(at / TABLE) * TABLE;
    int p = (int)at; float part = (float)(at - p);
    float high = more[p] + (more[p + 1] - more[p]) * part, low = less[p] + (less[p + 1] - less[p]) * part;
    n->out[0][i] = high + (low - high) * mix;
    at += f * SCALE;
  }
  n->position = at;
}

/* ---- The graph (render thread) ---- */
static const float SILENCE[N];
/* A node's input times g: the view of the only node feeding it, or the sum of several, made in the node's own block. */
NODE void gather(Wa *w, Node *n, float g, View *in) {
  int channels = 1, found = 0;
  if (n->inputs >= 0 && w->edge[n->inputs].next_in < 0) { /* the usual case */
    Node *from = &w->node[w->edge[n->inputs].from];
    pull(w, from);
    n->silent = from->silent; n->channels = from->channels;
    if (from->silent) return;
    if (from->line) {
      if (n->type == WA_GAIN) { n->line = 1; n->ends[0] = from->ends[0] * g; n->ends[1] = from->ends[1] * g; return; }
      solid(from);
    }
    *in = from->view; in->g[0] *= g; in->g[1] *= g;
    return;
  }
  const Node *heard[8];
  for (int e = n->inputs; e >= 0; e = w->edge[e].next_in) {
    Node *from = &w->node[w->edge[e].from];
    pull(w, from);
    if (from->channels > channels) channels = from->channels;
  }
  for (int e = n->inputs, count = 0; e >= 0; ) {
    Node *from = &w->node[w->edge[e].from];
    e = w->edge[e].next_in;
    if (!from->silent) { solid(from); heard[count++] = from; }
    if (!count || (e >= 0 && count < 8)) continue;
    if (!found && count == 1) { *in = heard[0]->view; in->g[0] *= g; in->g[1] *= g; found = 1; break; }
    for (int c = 0; c < channels; c++) for (int i = 0; i < N; i += 32) {
#pragma STDC FP_CONTRACT ON
      float *y = n->out[c] + i; F4 a[8];
      for (int v = 0; v < 8; v++) a[v] = found ? load(y + 4 * v) : (F4){0};
      for (int m = 0; m < count; m++) { const float *x = heard[m]->view.x[c] + i, k = heard[m]->view.g[c] * g; for (int v = 0; v < 8; v++) a[v] += load(x + 4 * v) * k; }
      for (int v = 0; v < 8; v++) store(y + 4 * v, a[v]);
    }
    *in = (View){{n->out[0], n->out[channels - 1]}, {1, 1}};
    found = 1; count = 0;
  }
  n->silent = !found; n->channels = (uint8_t)channels;
}
NODE void compute(Wa *w, Node *n);
NODE void work(Wa *w, Node *n) {
  if (n->pass == w->pass) { /* a loop: last quantum's block is used */
    if (!n->looped) { n->looped = 1; n->line = 0; memset(n->out, 0, sizeof n->out); n->view = (View){{n->out[0], n->out[1]}, {1, 1}}; }
    return;
  }
  const int pans = n->type == WA_PANNER;
  if ((n->type != WA_GAIN && !pans) || n->inputs < 0 || w->edge[n->inputs].next_in >= 0 || n->looped || !constant(w, &n->param[0])) { compute(w, n); return; }
  /* A fixed gain or panner fed by one node is only a pair of factors. */
  Node *from = &w->node[w->edge[n->inputs].from];
  if (from->pass != w->pass) { n->pass = w->pass; n->busy = 1; work(w, from); n->busy = 0; }
  if (from->busy || from->line || n->looped || (pans && from->channels > 1)) { compute(w, n); return; }
  n->pass = w->pass; n->line = 0;
  n->silent = from->silent; n->channels = pans ? 2 : from->channels;
  if (n->silent) return;
  float l = n->param[0].value, r = l;
  if (pans) {
    l = clampf(l, -1, 1);
    if (l != n->u.pan.at || !n->u.pan.mono) { pan_gains(l, 1, &n->u.pan.l, &n->u.pan.r); n->u.pan.at = l; n->u.pan.mono = 1; }
    l = n->u.pan.l; r = n->u.pan.r;
  } else if (l == 0) { n->silent = 1; return; }
  n->view.x[0] = from->view.x[0]; n->view.x[1] = from->view.x[1];
  n->view.g[0] = from->view.g[0] * l; n->view.g[1] = from->view.g[1] * r;
}
NODE void compute(Wa *w, Node *n) {
  n->pass = w->pass; n->busy = 1;
  View in = {{SILENCE, SILENCE}, {1, 1}};
  const float *const own[2] = {n->out[0], n->out[1]};
  int type = n->type;
  if (type == WA_GAIN && constant(w, &n->param[0])) {
    const float g = n->param[0].value;
    n->line = 0;
    gather(w, n, g, &in);
    if (g == 0) { n->silent = 1; n->line = 0; }
  } else {
    if (type != WA_SOURCE && type != WA_OSCILLATOR) { gather(w, n, 1, &in); if (!n->silent && type != WA_GAIN) plain(n, &in); }
    n->line = 0;
    if (type == WA_PANNER && n->channels == 1 && constant(w, &n->param[0])) {
      const float at = clampf(n->param[0].value, -1, 1);
      if (at != n->u.pan.at || !n->u.pan.mono) { pan_gains(at, 1, &n->u.pan.l, &n->u.pan.r); n->u.pan.at = at; n->u.pan.mono = 1; }
      in.g[0] *= n->u.pan.l; in.g[1] *= n->u.pan.r;
      n->channels = 2;
    } else {
      n->view = (View){{own[0], own[1]}, {1, 1}};
      switch (type) {
        case WA_GAIN: gain(w, n, &in); break;
        case WA_BIQUAD: biquad(w, n, in.x); break;
        case WA_OSCILLATOR: oscillator(w, n); break;
        case WA_DELAY: delay(w, n, in.x); break;
        case WA_PANNER: panner(w, n, in.x); n->channels = 2; break;
        case WA_SOURCE: source(w, n); break;
        case WA_COMPRESSOR: compressor(w, n, in.x); break;
        default: n->view = in; break;
      }
      in = n->view;
      if (n->channels == 1) in.x[1] = in.x[0];
    }
  }
  if (n->looped) {
    solid(n);
    if (n->line == 0 && !n->silent) {
      plain(n, &in);
      for (int c = 0; c < n->channels; c++) if (in.x[c] != n->out[c]) memcpy(n->out[c], in.x[c], sizeof n->out[c]);
      in = (View){{n->out[0], n->out[n->channels - 1]}, {1, 1}};
    }
  }
  n->view = in; n->busy = 0;
}

static void cut(Wa *w, int16_t e) {
  Edge *x = &w->edge[e]; Node *to = &w->node[x->to];
  int16_t *at = x->param < 0 ? &to->inputs : &to->param[x->param].inputs;
  while (*at != e) at = &w->edge[*at].next_in;
  *at = x->next_in;
  at = &w->node[x->from].outputs;
  while (*at != e) at = &w->edge[*at].next_out;
  *at = x->next_out;
  x->next_in = w->free_edge; w->free_edge = e;
}
static void join(Wa *w, int from, int to, int param) {
  Node *a = &w->node[from], *b = &w->node[to];
  if (!a->used || !b->used) return;
  for (int e = a->outputs; e >= 0; e = w->edge[e].next_out) if (w->edge[e].to == to && w->edge[e].param == param) return;
  int16_t e = w->free_edge, *in = param < 0 ? &b->inputs : &b->param[param].inputs;
  if (e < 0) { atomic_fetch_add_explicit(&w->lost, 1, memory_order_relaxed); return; }
  w->free_edge = w->edge[e].next_in;
  w->edge[e] = (Edge){(int16_t)from, (int16_t)to, *in, a->outputs, (int8_t)param};
  *in = e; a->outputs = e;
}
/* Frees what the script has let go of, unless sound can still come from it or
 * pass through it. Followed from the live end, so released loops go too. */
static void sweep(Wa *w) {
  int16_t stack[WA_NODES]; uint8_t keep[WA_NODES] = {1}; int depth = 0;
  for (int16_t i = 1; i < w->top; i++) {
    const Node *n = &w->node[i];
    int tail = n->type == WA_BIQUAD || n->type == WA_DELAY || n->type == WA_COMPRESSOR;
    int sounding = tail && !n->silent && n->outputs >= 0 && n->pass == w->pass;
    if (n->used && (!n->released || n->state == SCHEDULED || n->state == PLAYING || sounding)) { keep[i] = 1; stack[depth++] = i; }
  }
  while (depth) {
    int e = w->node[stack[--depth]].outputs;
    for (; e >= 0; e = w->edge[e].next_out) {
      int16_t to = w->edge[e].to;
      if (w->edge[e].param < 0 && !keep[to]) { keep[to] = 1; stack[depth++] = to; }
    }
  }
  for (int i = 1; i < w->top; i++) {
    Node *n = &w->node[i];
    if (!n->used || keep[i]) continue;
    while (n->outputs >= 0) cut(w, n->outputs);
    while (n->inputs >= 0) cut(w, n->inputs);
    for (int p = 0; p < n->params; p++) {
      while (n->param[p].inputs >= 0) cut(w, n->param[p].inputs);
      drop_events(w, n->param[p].events);
    }
    n->used = 0;
    note(w, n, 1);
  }
}
static void begin_source(Node *n, const Command *c) {
  n->start = c->a; n->state = SCHEDULED; n->cruise = 0;
  if (n->type != WA_SOURCE || !n->buffer) return;
  double length = (double)n->buffer->frames / n->buffer->rate;
  n->offset = fmin(fmax(c->b, 0), length); n->grain = 1;
  if (c->c < 0) n->duration = length - n->offset;
  else if (n->loop) { n->duration = c->c; n->stop = n->start + c->c; }
  else n->duration = fmin(c->c, length - n->offset);
  if (n->loop) n->grain = 0;
}
static void set_times(Node *n) { n->first = frame_at(n->start, WA_RATE, ceil); n->end = n->stop < 0 ? INFINITY : frame_at(n->stop, WA_RATE, ceil); }
static void apply(Wa *w, const Command *c) {
  Node *n = &w->node[c->node];
  Param *p = c->param >= 0 && c->param < WA_PARAMS ? &n->param[c->param] : NULL;
  if (c->op == CREATE) {
    memset(n, 0, offsetof(Node, out));
    n->used = 1; n->type = c->kind; n->channels = 1; n->silent = 1; n->inputs = n->outputs = -1; n->stop = -1; n->end = INFINITY; n->params = SPEC[c->kind].params;
    for (int i = 0; i < WA_PARAMS; i++) {
      n->param[i] = (Param){.value = SPEC[c->kind].p[i].initial, .low = SPEC[c->kind].p[i].low, .high = SPEC[c->kind].p[i].high, .events = -1, .inputs = -1};
      atomic_store_explicit(&w->seen[c->node][i], n->param[i].value, memory_order_relaxed);
    }
    if (n->type == WA_DELAY) { n->u.line = c->data; n->param[0].high = n->u.line->most; }
    if (n->type == WA_COMPRESSOR) n->u.squash = c->data;
    if (c->node >= w->top) w->top = c->node + 1;
    return;
  }
  if (!n->used) return; /* its creation was lost */
  switch ((Op)c->op) {
    case RELEASE: n->released = 1; break;
    case CONNECT: join(w, c->node, c->other, c->param); break;
    case DISCONNECT:
      for (int16_t e = n->outputs, next; e >= 0; e = next) { next = w->edge[e].next_out; if (c->other == UINT16_MAX || w->edge[e].to == c->other) cut(w, e); }
      break;
    case KIND: n->kind = c->kind; if (n->type == WA_OSCILLATOR) n->cruise = 0; n->u.eq.ready = n->type == WA_BIQUAD ? 0 : n->u.eq.ready; break;
    case BUFFER: n->buffer = c->data; n->cruise = 0; if (n->state == SCHEDULED) { begin_source(n, &(Command){.a = n->start, .c = -1}); set_times(n); } break;
    case LOOP: n->cruise = 0; n->loop = c->kind; n->loop_start = c->a; n->loop_end = c->b; break;
    case START: if (n->state == IDLE) { begin_source(n, c); set_times(n); } break;
    case STOP: n->stop = c->a; set_times(n); break;
    case SET: p->value = c->value; /* and an event, as below */ __attribute__((fallthrough));
    case AT: insert_event(w, p, (Event){.time = c->a, .value = c->value, .tau = c->tau, .type = c->kind}); break;
    case CANCEL: cancel_events(w, p, c->a); break;
    case HOLD: hold_events(w, p, c->a); break;
    default: break;
  }
}
static void drain(Wa *w) {
  uint32_t at = atomic_load_explicit(&w->applied, memory_order_relaxed), end = atomic_load_explicit(&w->posted, memory_order_acquire);
  if (at == end) return;
  for (; at != end; at++) apply(w, &w->command[at % COMMANDS]);
  atomic_store_explicit(&w->applied, end, memory_order_release);
}
/* Decaying filters fade into denormal numbers, which are slow. Flush them to zero here only. */
static uint64_t flush_denormals(void) {
#ifdef __aarch64__
  uint64_t old; __asm__ volatile("mrs %0, fpcr" : "=r"(old));
  __asm__ volatile("msr fpcr, %0" : : "r"(old | 1u << 24));
  return old;
#else
  return 0;
#endif
}
static void restore_denormals(uint64_t old) {
#ifdef __aarch64__
  __asm__ volatile("msr fpcr, %0" : : "r"(old));
#else
  (void)old;
#endif
}
int wa_render(Wa *w, float *out, int frames) {
  uint64_t mode = flush_denormals();
  int done = 0;
  for (; done < frames; done += N, out += 2 * N) {
    drain(w);
    if (atomic_load_explicit(&w->paused, memory_order_relaxed)) { memset(out, 0, (size_t)(frames - done) * 2 * sizeof *out); break; }
    w->pass++;
    Node *d = &w->node[0];
    pull(w, d);
    /* Sources nobody listens to still reach their end. */
    for (int i = 1; i < w->top; i++) { Node *n = &w->node[i]; if (n->used && (n->state == SCHEDULED || n->state == PLAYING)) pull(w, n); }
    if (d->silent) memset(out, 0, 2 * N * sizeof *out);
    else {
      solid(d);
      const View v = d->view;
      UNROLL for (int i = 0; i < N; i += 4) {
        const F4 l = load(v.x[0] + i) * v.g[0], r = load(v.x[1] + i) * v.g[1];
        store(out + 2 * i, __builtin_shufflevector(l, r, 0, 4, 1, 5)); store(out + 2 * i + 4, __builtin_shufflevector(l, r, 2, 6, 3, 7));
      }
    }
    if (w->pass % 16 == 0) sweep(w);
    w->frame += N;
    atomic_store_explicit(&w->clock, w->frame, memory_order_release);
  }
  restore_denormals(mode);
  return done;
}

/* ---- Script thread ---- */
Wa *wa_new(void) {
  Wa *w = calloc(1, (sizeof *w + 63) & ~(size_t)63);
  if (!w) return NULL;
  for (int i = 0; i < EDGES; i++) w->edge[i].next_in = (int16_t)(i + 1 < EDGES ? i + 1 : -1);
  for (int i = 0; i < EVENTS; i++) w->event[i].next = (int16_t)(i + 1 < EVENTS ? i + 1 : -1);
  for (int i = WA_NODES - 1; i > 0; i--) w->spare[w->spares++] = (uint16_t)i;
  w->handle[0].taken = 1; w->top = 1;
  w->node[0] = (Node){.used = 1, .channels = 1, .silent = 1, .inputs = -1, .outputs = -1};
  return w;
}
static void reclaim(Wa *w, int node) {
  Handle *h = &w->handle[node];
  wa_buffer_drop(h->buffer); free(h->memory);
  *h = (Handle){0};
  w->spare[w->spares++] = (uint16_t)node;
}
void wa_free(Wa *w) {
  if (!w) return;
  for (int i = 0; i < WA_NODES; i++) { wa_buffer_drop(w->handle[i].buffer); free(w->handle[i].memory); }
  for (int i = 0; i < WA_SHAPES; i++) free(atomic_load(&w->waves[i]));
  free(w);
}
void wa_flush(Wa *w) { atomic_store_explicit(&w->posted, w->head, memory_order_release); }
static int post(Wa *w, Command c) {
  for (int tries = 0; w->head - atomic_load_explicit(&w->applied, memory_order_acquire) >= COMMANDS; tries++) {
    if (tries == 200) { atomic_fetch_add_explicit(&w->lost, 1, memory_order_relaxed); return 0; } /* nobody is rendering */
    wa_flush(w);
    nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  w->command[w->head++ % COMMANDS] = c;
  return 1;
}
double wa_time(const Wa *w) { return (double)atomic_load_explicit(&w->clock, memory_order_acquire) / WA_RATE; }
void wa_suspend(Wa *w, int on) { atomic_store_explicit(&w->paused, on, memory_order_relaxed); }
int wa_suspended(const Wa *w) { return atomic_load_explicit(&w->paused, memory_order_relaxed); }

/* The next note, or NULL. Freed slots are put back here. */
static int next_note(Wa *w, int freed_only) {
  for (;;) {
    uint32_t at = atomic_load_explicit(&w->read, memory_order_relaxed);
    if (at == atomic_load_explicit(&w->noted, memory_order_acquire)) return -1;
    Note n = w->note[at % NOTES];
    if (!n.freed && freed_only) return -1;
    atomic_store_explicit(&w->read, at + 1, memory_order_release);
    if (!n.freed) return n.node;
    reclaim(w, n.node);
  }
}
WaNode wa_next_ended(Wa *w) { return next_note(w, 0); }
static int need_waves(Wa *w, int shape) {
  if (atomic_load_explicit(&w->waves[shape], memory_order_relaxed)) return 1;
  Waves *t = make_waves(shape);
  atomic_store_explicit(&w->waves[shape], t, memory_order_release);
  return t != NULL;
}
WaNode wa_create(Wa *w, WaType type, double max_delay) {
  if (!w->spares) next_note(w, 1);
  if (!w->spares) return -1;
  void *memory = NULL;
  if (type == WA_DELAY) {
    unsigned size = N + (unsigned)frame_at(max_delay, WA_RATE, ceil);
    Line *l = memory = calloc(1, sizeof *l + 2 * (size_t)size * sizeof(float));
    if (!l) return -1;
    l->size = l->quiet = size; l->most = (float)max_delay;
  }
  if (type == WA_COMPRESSOR) {
    Squash *s = memory = calloc(1, sizeof *s);
    if (!s) return -1;
    s->gain = 1; s->worst_attack = -1; s->write = PRE_DELAY;
  }
  if (type == WA_OSCILLATOR && !need_waves(w, WA_SINE)) return -1;
  int node = w->spare[--w->spares];
  Handle *h = &w->handle[node];
  *h = (Handle){.type = (uint8_t)type, .taken = 1, .memory = memory};
  for (int i = 0; i < SPEC[type].params; i++) { h->shadow[i] = SPEC[type].p[i].initial; h->posted[i] = w->head + 1; }
  if (!post(w, (Command){.op = CREATE, .kind = (uint8_t)type, .param = -1, .node = (uint16_t)node, .data = memory})) { reclaim(w, node); return -1; }
  return node;
}
static int known(const Wa *w, WaNode n) { return n >= 0 && n < WA_NODES && w->handle[n].taken; }
#define POST(n, ...) do { if (known(w, n)) post(w, (Command){.node = (uint16_t)(n), __VA_ARGS__}); } while (0)
void wa_release(Wa *w, WaNode n) { if (n) POST(n, .op = RELEASE); }
void wa_connect(Wa *w, WaNode from, WaNode to) { if (known(w, to)) POST(from, .op = CONNECT, .other = (uint16_t)to, .param = -1); }
void wa_connect_param(Wa *w, WaNode from, WaNode to, int p) { if (known(w, to)) POST(from, .op = CONNECT, .other = (uint16_t)to, .param = (int8_t)p); }
void wa_disconnect(Wa *w, WaNode from, WaNode to) { POST(from, .op = DISCONNECT, .other = to < 0 ? UINT16_MAX : (uint16_t)to); }
void wa_kind(Wa *w, WaNode n, int kind) {
  if (known(w, n) && w->handle[n].type == WA_OSCILLATOR && !need_waves(w, kind)) return;
  POST(n, .op = KIND, .kind = (uint8_t)kind);
}
WaBuffer *wa_buffer(unsigned channels, unsigned frames, unsigned rate) {
  if (channels < 1 || channels > 2 || !frames || !rate) return NULL;
  WaBuffer *b = calloc(1, sizeof *b + (size_t)channels * frames * sizeof(float));
  if (b) { b->channels = channels; b->frames = frames; b->rate = rate; atomic_init(&b->refs, 1); }
  return b;
}
void wa_buffer_drop(WaBuffer *b) { if (b && atomic_fetch_sub(&b->refs, 1) == 1) free(b); }
void wa_set_buffer(Wa *w, WaNode n, WaBuffer *b) {
  if (!known(w, n) || w->handle[n].buffer) return;
  atomic_fetch_add(&b->refs, 1);
  w->handle[n].buffer = b;
  POST(n, .op = BUFFER, .data = b);
}
void wa_loop(Wa *w, WaNode n, int on, double start, double end) { POST(n, .op = LOOP, .kind = on != 0, .a = start, .b = end); }
void wa_start(Wa *w, WaNode n, double when, double offset, double duration) { POST(n, .op = START, .a = fmax(when, wa_time(w)), .b = offset, .c = duration); }
void wa_stop(Wa *w, WaNode n, double when) { POST(n, .op = STOP, .a = fmax(when, 0)); }

void wa_set(Wa *w, WaNode n, int p, float value) {
  if (!known(w, n)) return;
  Handle *h = &w->handle[n];
  h->shadow[p] = value;
  POST(n, .op = SET, .kind = EV_SET, .param = (int8_t)p, .value = value, .a = wa_time(w));
  h->posted[p] = w->head;
}
float wa_get(const Wa *w, WaNode n, int p) {
  const Handle *h = &w->handle[n];
  /* Until the render thread has the last value set, answer from here. */
  if ((int32_t)(h->posted[p] - atomic_load_explicit(&w->applied, memory_order_acquire)) > 0) return h->shadow[p];
  return atomic_load_explicit(&w->seen[n][p], memory_order_relaxed);
}
#define EVENT(n, p, type, v, t, k) POST(n, .op = AT, .kind = type, .param = (int8_t)(p), .value = v, .a = t, .tau = k)
void wa_set_at(Wa *w, WaNode n, int p, float v, double t) { EVENT(n, p, EV_SET, v, t, 0); }
void wa_linear_to(Wa *w, WaNode n, int p, float v, double t) { EVENT(n, p, EV_LINEAR, v, t, 0); }
void wa_exponential_to(Wa *w, WaNode n, int p, float v, double t) { EVENT(n, p, EV_EXPONENTIAL, v, t, 0); }
void wa_target_at(Wa *w, WaNode n, int p, float v, double t, double tau) { if (tau <= 0) EVENT(n, p, EV_SET, v, t, 0); else EVENT(n, p, EV_TARGET, v, t, (float)tau); }
void wa_cancel(Wa *w, WaNode n, int p, double t) { POST(n, .op = CANCEL, .param = (int8_t)p, .a = t); }
void wa_cancel_hold(Wa *w, WaNode n, int p, double t) { POST(n, .op = HOLD, .param = (int8_t)p, .a = t); }
float wa_reduction(const Wa *w, WaNode n) { return atomic_load_explicit(&w->reduction[n], memory_order_relaxed); }
void wa_stats(Wa *w, int *nodes, unsigned *lost) { *nodes = WA_NODES - 1 - w->spares; *lost = atomic_load_explicit(&w->lost, memory_order_relaxed); }
