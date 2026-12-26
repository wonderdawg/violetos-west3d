#include "sounds.h"
#include "workers.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#pragma STDC FP_CONTRACT OFF
/* The sums are the script's own, in its order and in doubles, so that each
 * sample has the same bits. */
static const double PI = 3.141592653589793;
static double least(double a, double b) { return a < b ? a : b; }
static double most(double a, double b) { return a > b ? a : b; }

/* ---- Random numbers ---- */
static uint32_t shared;
static double draw(uint32_t *v) { *v = *v * 1664525u + 1013904223u; return *v / 4294967296.; }
void sounds_seed(uint32_t state) { shared = state; }
double sounds_random(void) { return draw(&shared); }
void sounds_wind(float *out, unsigned n) { for (unsigned i = 0; i < n; i++) out[i] = (float)(draw(&shared) - .5); }

/* ---- throat.js record() ---- */
enum { RATE = 22050 };
static const struct { const char *name; double time, base; } throats[THROATS] = {
    {"angry", .47, 134}, {"howl", .94, 133}, {"die", 1.05, 83}, {"snarl", .84, 119}, {"flareCry", 1.17, 112}, {"scald", .59, 245}, {"brushFire", .54, 0}};
static double length_of(int k, int take) { return throats[k].time * (.92 + .081 * take); }
static unsigned throat_frames(int k, int take) { return (unsigned)floor(length_of(k, take) * RATE + .5); }
typedef struct { double r, a, b, a1, a2; } Formant;
static Formant formant(double hz, double band) {
  const double r = exp(-PI * band / RATE);
  return (Formant){r, 2 * r * cos(hz * (PI * 2 / RATE)), r * r, 0, 0};
}
static double sing(Formant *f, double v) {
  const double y = v * (1 - f->r) + f->a * f->a1 - f->b * f->a2;
  f->a2 = f->a1; f->a1 = y;
  return y;
}
static void throat(float *out, unsigned n, int k, int take, uint32_t seed) {
  const char *name = throats[k].name;
  const double base = throats[k].base, dur = length_of(k, take), step = PI * 2 / RATE;
  const int human = !strcmp(name, "scald"), loud = !strcmp(name, "flareCry"), snarling = !strcmp(name, "snarl");
  const int rough = snarling || !strcmp(name, "angry"), fall = !strcmp(name, "die");
  const double size = (human ? 1.42 : rough ? .8 : 1) * (.92 + take * .07);
  Formant first = formant(size * 502, 105), next = formant(size * 1190, 184), air = formant(size * 2280, 330);
  double upper = 0, f = 0, b = 0, breath = 0, shiver = 0, peak = .01, crack = 0, old = 0;
  for (unsigned i = 0; i < n; i++) {
    if (i % 1024 == 0) worker_breath();
    const double t = (double)i / RATE, u = t / dur, r = draw(&seed) * 2 - 1;
    breath += .073 * (r - breath);
    shiver += .005 * (r - shiver);
    double sample;
    if (!base) {
      if (r > .998) crack = pow(draw(&seed), 2);
      crack *= .973;
      sample = breath * .7 + (r - old) * crack * .36 + sing(&air, r) * .085;
      old = r;
    } else {
      const double rasp = sin(2 * PI * t * (rough ? 28 : 17) + take + sin(t * 21) * 1.6);
      const double lilt = take == 0 ? sin(11 * u) * .08 : take == 1 ? sin(16 * u + .45) * .19 : sin(6 * u) * .11;
      const double arc = fall ? 1.46 - 1.17 * u : rough ? 1.32 - .61 * u + .18 * sin(8 * u) : .73 + (loud ? 1.9 : 1.18) * (1 - exp(-u * 19)) * pow(1 - u, 1.18);
      const double d = base * step * (arc + lilt + shiver * .83 + .037 * rasp);
      f += d; b += d * (human ? .997 : .53 + take * .043) + shiver * .035;
      const double sf = sin(f), sb = sin(b), valve = most(0, sf + .26 * sin(2 * f) - .5);
      const double reed = pow(valve, 2) * (.91 + .38 * rasp) + sb * .11;
      const double source = reed + (r - breath) * (.033 + .08 * u + valve * .162);
      const double body = sing(&first, source), mouth = sing(&next, source), hiss = sing(&air, source);
      sample = tanh(5 * (body * (1.6 - u) + mouth * (.58 + u) + hiss * .48 + (human ? .014 : .043) * sin(b + 1.04 * sf) + .12 * breath));
      if (snarling) {
        const double arch = (1 - exp(-u * 14)) * pow(1 - u, 1.4);
        upper += step * (289 + 1170 * arch) * (1 + shiver * .84 + .07 * rasp + .078 * take);
        const double rasping = sin(upper + .89 * sf + r * .29);
        sample = .81 * sample + arch * (.55 + rasp * .21) * tanh(rasping * (1.09 + .64 * sb) + .27 * r);
      }
      sample *= .85 + .09 * rasp + .08 * sin(t * (take + 6) * 4);
    }
    const double v = sample * least(1, t * 49) * pow(1 - u, base ? .72 : .43) * least(1, (dur - t) * 21);
    out[i] = (float)v; peak = most(peak, fabs(v));
  }
  for (unsigned i = 0; i < n; i++) out[i] = (float)(out[i] / peak);
}

/* ---- foley.js make() ---- */
static const struct { double initial, low, decay, edge, rasp, lag, bounce; } voices[MARKS] = {
    {196, 68, .174, 1760, .27, .041, .16}, {313, 119, .076, 2410, .22, .018, .12}, {355, 98, .105, 4340, .31, .027, .18}, {152, 53, .220, 1390, .51, .029, .46},
    {242, 62, .191, 2980, .37, .058, .21}, {218, 76, .141, 2160, .31, .038, .31}, {282, 87, .069, 1530, .36, .014, .17}, {130, 64, .215, 3960, .73, .052, .35}};
static unsigned mark_frames(int slot) { return (unsigned)ceil(WA_RATE * (voices[slot].decay + voices[slot].lag + .055)); }
static double pole(double f) { return 1 - exp(-6.283 * f / WA_RATE); }
static void mark(float *out, unsigned n, int slot, int shell, int take) {
  const double initial = voices[slot].initial, low = voices[slot].low, decay = voices[slot].decay, edge = voices[slot].edge;
  const double rasp = voices[slot].rasp, lag = voices[slot].lag, bounce = voices[slot].bounce;
  uint32_t v = 631u + (uint32_t)take * 281 + (uint32_t)slot * 757 + (uint32_t)shell * 149;
#define NOISE() (v = v * 1664525u + 1013904223u, v / 2147483648. - 1)
  const double colour = 1 + .049 * NOISE();
  const int flame = slot == 7, scatter = slot == 3;
  const double mid = pole(shell ? 870 : 580), hi = pole(edge * colour), bass = pole(153);
  double lo = 0, skin = 0, top = 0, phase = 0, peak = 0;
  for (unsigned i = 0; i < n; i++) {
    if (i % 1024 == 0) worker_breath();
    const double t = (double)i / WA_RATE, x = t / decay, k = t - lag, w = NOISE();
    lo += (w - lo) * bass; skin += (w - skin) * mid; top += (w - top) * hi;
    const double hz = (low + (initial - low) * exp(-x * 13)) * colour * (shell ? .78 : 1);
    phase += 6.283 * hz / WA_RATE;
    const double hit = exp(-x * 6), click = exp(-x * 32), tear = exp(-x * 4.6);
    const double tap = k < 0 ? 0 : bounce * exp(-k * 67);
    const double rough = (skin - lo) * (1.43 * tear + tap);
    const double thud = .54 * sin(phase) + .16 * sin(1.84 * phase + .13);
    double s = thud * hit + rough + (top - skin) * (click * 1.35 + rasp * tear + tap);
    if (shell) s += .21 * sin(3.49 * phase + .3) * exp(-x * 9) + (w - top) * click * .38;
    if (scatter && t > .012) s += (top - lo) * .73 * exp(-fabs(t - .019) * 175);
    if (flame) s = (top - skin) * tear * (.87 + .37 * sin(t * 157)) + rough * .69 + thud * .13 * hit;
    out[i] = (float)(tanh(s * 1.47) * least(least(1, t / .00095), most(0, 1 - x)));
    peak = most(peak, fabs((double)out[i]));
  }
#undef NOISE
  for (unsigned i = 0; i < n; i++) out[i] = (float)(out[i] / most(.01, peak));
}

/* ---- Which take ---- */
unsigned sounds_frames(int i) { return i < THROATS * TAKES ? throat_frames(i / TAKES, i % TAKES) : mark_frames((i - THROATS * TAKES) / (TAKES * 2)); }
void sounds_make(int i, float *out) {
  const unsigned n = sounds_frames(i);
  /* Each take of a voice has noise of its own: the script's would depend on every sound before it. */
  if (i < THROATS * TAKES) { throat(out, n, i / TAKES, i % TAKES, 0x9e3779b9u * (uint32_t)(i + 1)); return; }
  i -= THROATS * TAKES;
  mark(out, n, i / (TAKES * 2), i / TAKES % 2, i % TAKES);
}
int sounds_throat(const char *name, int take, unsigned n) {
  for (int k = 0; k < THROATS; k++) {
    if (strcmp(name, throats[k].name) || take < 0 || take >= TAKES || n != throat_frames(k, take)) continue;
    /* Leave the shared numbers where the script's loop would have left them. */
    for (unsigned i = 0; i < n; i++) if (draw(&shared) * 2 - 1 > .998 && !throats[k].base) draw(&shared);
    return k * TAKES + take;
  }
  return -1;
}
int sounds_mark(int slot, int shell, int take, unsigned n) {
  if (slot < 0 || slot >= MARKS || shell < 0 || shell > 1 || take < 0 || take >= TAKES || n != mark_frames(slot)) return -1;
  return THROATS * TAKES + (slot * 2 + shell) * TAKES + take;
}

extern const uint8_t west_samples[], west_samples_end[];
/* 16-bit differences, low bytes then high bytes: see port/sound/README.md. */
WaBuffer *sounds_samples(void) {
  enum { SAMPLES = 5911728 };
  uLongf bytes = SAMPLES * 2;
  WaBuffer *b = wa_buffer(1, SAMPLES, WA_RATE);
  uint8_t *raw = malloc(bytes);
  if (raw && b && uncompress(raw, &bytes, west_samples, (uLong)(west_samples_end - west_samples)) == Z_OK && bytes == SAMPLES * 2) {
    float *out = wa_channel(b, 0);
    uint16_t v = 0;
    for (int i = 0; i < SAMPLES; i++) { v = (uint16_t)(v + (raw[i] | raw[SAMPLES + i] << 8)); out[i] = (float)(int16_t)v * (1.f / 24576); }
  } else { wa_buffer_drop(b); b = NULL; }
  free(raw);
  return b;
}
