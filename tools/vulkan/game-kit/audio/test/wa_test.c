/* wa_test cases SCRIPT PCM RATE OUT NAMES...   run test/cases.js on wa.c, write OUT/NAME.f32
 * wa_test live SCRIPT PCM RATE CASE SECONDS    the same against the clock, through wa_out's thread
 * wa_test api SCRIPT PCM RATE                  what scripts may ask of an AudioContext
 * wa_test churn SEED                           random graphs from C, looking for leaks and bad memory
 * wa_test cost SCRIPT PCM RATE [SECONDS]       CPU time of Dead West's graph with 12 voices */
#include "../wa_js.h"
#include "../wa_out.h"
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __APPLE__
#include <libproc.h>
#include <unistd.h>
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
static JSRuntime *rt;
static JSContext *js;
static Wa *now;
static float *sprite; static unsigned sprite_frames, sprite_rate;

static char *slurp(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(1); }
  fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); rewind(f);
  char *p = malloc(*size + 1);
  CHECK(p && fread(p, 1, *size, f) == *size);
  p[*size] = 0; fclose(f);
  return p;
}
static void check(JSValue v) {
  if (JS_IsException(v)) {
    JSValue e = JS_GetException(js), stack = JS_GetPropertyStr(js, e, "stack");
    const char *a = JS_ToCString(js, e), *b = JS_ToCString(js, stack);
    fprintf(stderr, "%s\n%s\n", a, b); exit(1);
  }
  JS_FreeValue(js, v);
}
static void jobs(void) { JSContext *c; int r; while ((r = JS_ExecutePendingJob(rt, &c)) > 0) {} CHECK(r == 0); }
static void turn(void) { jobs(); wa_js_poll(js); jobs(); wa_js_poll(js); }
static int decode(const void *bytes, size_t n, float **pcm, unsigned *frames, unsigned *channels, unsigned *rate) {
  (void)bytes; (void)n;
  *pcm = malloc(sprite_frames * sizeof(float));
  memcpy(*pcm, sprite, sprite_frames * sizeof(float));
  *frames = sprite_frames; *channels = 1; *rate = sprite_rate;
  return 0;
}
static void opened(Wa *w) { now = w; }
static void script_open(const char *path, const char *pcm, const char *rate) {
  size_t n;
  sprite = (float *)slurp(pcm, &n); sprite_frames = (unsigned)(n / 4); sprite_rate = (unsigned)atoi(rate);
  rt = JS_NewRuntime(); js = JS_NewContext(rt); JS_SetMaxStackSize(rt, 1 << 20);
  wa_decode = decode; wa_js_opened = opened;
  JSValue global = JS_GetGlobalObject(js);
  wa_js_init(js, global);
  JS_FreeValue(js, global);
  char *text = slurp(path, &n);
  check(JS_Eval(js, text, n, "cases.js", JS_EVAL_TYPE_GLOBAL));
  free(text);
}
static void script_close(void) { wa_js_free(js); JS_RunGC(rt); JS_FreeContext(js); JS_FreeRuntime(rt); free(sprite); }
static double eval(const char *format, ...) {
  char text[200]; va_list a; double d = 0;
  va_start(a, format); vsnprintf(text, sizeof text, format, a); va_end(a);
  JSValue v = JS_Eval(js, text, strlen(text), "test", JS_EVAL_TYPE_GLOBAL);
  if (!JS_IsException(v)) JS_ToFloat64(js, &d, v);
  check(v);
  return d;
}
static double cpu(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

static void cases(int count, char **names, const char *out) {
  for (int i = 0; i < count; i++) {
    unsigned frames = (unsigned)eval("begin('%s')", names[i]), at = 0;
    float *x = calloc(frames, 2 * sizeof *x);
    turn();
    double t = cpu(), spent = 0;
    for (; at < frames; at += WA_QUANTUM) {
      eval("due(%u)", at / WA_QUANTUM);
      turn();
      t = cpu(); wa_render(now, x + 2 * at, WA_QUANTUM); spent += cpu() - t;
    }
    char path[1000]; snprintf(path, sizeof path, "%s/%s.f32", out, names[i]);
    FILE *f = fopen(path, "wb"); CHECK(f && fwrite(x, 8, frames, f) == frames); fclose(f);
    if (!strcmp(names[i], "dead-west")) { snprintf(path, sizeof path, "%s/%s.wav", out, names[i]); CHECK(!wa_wav(path, x, frames)); }
    int nodes; unsigned lost; wa_stats(now, &nodes, &lost);
    printf("{\"name\":\"%s\",\"load\":%.6f,\"nodes\":%d,\"lost\":%u}\n", names[i], spent * WA_RATE / frames, nodes, lost);
    CHECK(!lost);
    eval("end()"); free(x);
  }
}
static _Atomic int stall; /* ms the output thread is to be held up for, once */
int wa_test_render(Wa *w, float *out, int frames) {
  int ms = atomic_exchange(&stall, 0);
  if (ms) nanosleep(&(struct timespec){0, ms * 1000000L}, NULL);
  return wa_render(w, out, frames);
}
static void live(const char *name, double seconds) {
  eval("begin('%s')", name); turn();
  WaOut *o = wa_out_start(now, 0);
  CHECK(o);
  double held = 0;
  for (double t = 0; t < seconds; t += .004) {
    eval("due(Math.round(%f*375))", t);
    turn();
    if (fabs(t - seconds / 2) < .002) { eval("ctx.realSuspend(),0"); turn(); held = wa_time(now); }
    if (fabs(t - seconds / 2 - .2) < .002) { CHECK(wa_time(now) - held < .02); eval("ctx.realResume(),0"); }
    nanosleep(&(struct timespec){0, 4000000}, NULL);
  }
  WaOutStats s = wa_out_stats(o), late[5];
  /* The same 60 ms delay again and again: it should soon stop being heard. */
  for (int i = 0; i < 5; i++) { stall = 60; nanosleep(&(struct timespec){0, 300000000}, NULL); late[i] = wa_out_stats(o); }
  CHECK(late[0].underruns > s.underruns && late[4].ahead_ms > 60);
  wa_out_stop(o);
  int nodes; unsigned lost; wa_stats(now, &nodes, &lost);
  printf("live: %.2f s played, %u underruns, %u errors, load %.2f%% (undisturbed %.2f%%, worst block %.1f ms), %.0f ms ahead, %d nodes\n", (double)s.frames / WA_RATE, s.underruns, s.errors, s.load * 100, s.undisturbed * 100, s.worst_ms, s.ahead_ms, nodes);
  printf("held up for 60 ms five times: underruns");
  for (int i = 0; i < 5; i++) printf(" %u", late[i].underruns - s.underruns);
  printf(", then %.0f ms ahead\n", late[4].ahead_ms);
  CHECK(!lost && !s.errors && s.device && s.frames > (seconds - .8) * WA_RATE);
  eval("end()");
}

static JSValue step(JSContext *c, JSValueConst self, int argc, JSValueConst *argv) {
  float out[2 * WA_QUANTUM]; int n = 0;
  JS_ToInt32(c, &n, argv[0]);
  wa_js_poll(c);
  while (n-- > 0) wa_render(now, out, WA_QUANTUM);
  return JS_UNDEFINED;
}
static JSValue turn_js(JSContext *c, JSValueConst self, int argc, JSValueConst *argv) { wa_js_poll(c); return JS_UNDEFINED; }
static void api(void) {
  JSValue global = JS_GetGlobalObject(js);
  JS_SetPropertyStr(js, global, "step", JS_NewCFunction(js, step, "step", 1));
  JS_SetPropertyStr(js, global, "turn", JS_NewCFunction(js, turn_js, "turn", 0));
  JS_FreeValue(js, global);
  JSValue p = JS_Eval(js, "api(step,turn)", 14, "api", JS_EVAL_TYPE_GLOBAL);
  for (int i = 0; i < 100 && JS_PromiseState(js, p) == JS_PROMISE_PENDING; i++) turn();
  if (JS_PromiseState(js, p) == JS_PROMISE_REJECTED) check(JS_Throw(js, JS_PromiseResult(js, p)));
  CHECK(JS_PromiseState(js, p) == JS_PROMISE_FULFILLED);
  JS_FreeValue(js, p);
  puts("api: ok");
}

static uint32_t seed;
static uint32_t draw(uint32_t n) { seed = seed * 1664525 + 1013904223; return (uint32_t)((uint64_t)seed * n >> 32); }
static float real(float low, float high) { return low + (high - low) * (float)draw(1 << 20) / (1 << 20); }
/* Any calls in any order must leave finite sound and, at the end, no nodes. */
static void churn(void) {
  static const int PARAMS[] = {0, 1, 4, 2, 1, 1, 2, 5};
  Wa *w = wa_new(); WaNode held[300]; WaType type[300]; int age[300], born = 0, count = 0; float out[2 * WA_QUANTUM];
  WaBuffer *b = wa_buffer(2, 5000, 32000);
  for (int i = 0; i < 10000; i++) b->data[i] = real(-1, 1);
  for (int step = 0; step < 60000; step++) {
    int i = count ? (int)draw((uint32_t)count) : 0, j = count ? (int)draw((uint32_t)count) : 0; double t = wa_time(w) + real(-.02f, .1f);
    if (t < 0) t = 0;
    switch (draw(14)) {
      case 0: case 1: if (count < 300) {
        WaType k = (WaType)(1 + draw(WA_TYPES - 1)); WaNode n = wa_create(w, k, .1);
        CHECK(n > 0);
        type[count] = k; age[count] = born++; held[count++] = n;
        if (k == WA_BIQUAD || k == WA_OSCILLATOR) wa_kind(w, n, (int)draw(k == WA_BIQUAD ? 8 : 4));
        if (k == WA_SOURCE) { wa_set_buffer(w, n, b); wa_loop(w, n, (int)draw(2), real(0, .1f), real(0, .2f)); }
      } break;
      case 2: if (count) { WaNode n = held[i]; if (type[i] == WA_SOURCE || type[i] == WA_OSCILLATOR) wa_stop(w, n, t); wa_release(w, n); count--; held[i] = held[count]; type[i] = type[count]; age[i] = age[count]; } break;
      case 3: case 4: case 5: if (count) { /* loops only without memory: a real echo may ring for ever */
        int plain = (type[i] == WA_GAIN || type[i] == WA_PANNER) && (type[j] == WA_GAIN || type[j] == WA_PANNER);
        if (!draw(4)) wa_connect(w, held[i], 0); else if (plain || age[i] < age[j]) wa_connect(w, held[i], held[j]);
      } break;
      case 6: if (count) wa_connect_param(w, held[i], held[j], (int)draw((uint32_t)PARAMS[type[j]])); break;
      case 7: if (count) wa_disconnect(w, held[i], draw(2) ? held[j] : -1); break;
      case 8: case 9: if (count && (type[i] == WA_SOURCE || type[i] == WA_OSCILLATOR)) { wa_start(w, held[i], t, real(0, .2f), draw(2) ? -1 : real(0, .1f)); wa_stop(w, held[i], t + real(0, .3f)); } break;
      default: if (count) {
        int p = (int)draw((uint32_t)PARAMS[type[i]]); float v = real(-2, 2) * (draw(3) ? 1 : 1000);
        switch (draw(7)) {
          case 0: wa_set(w, held[i], p, v); CHECK(wa_get(w, held[i], p) == v); break;
          case 1: wa_set_at(w, held[i], p, v, t); break;
          case 2: wa_linear_to(w, held[i], p, v, t); break;
          case 3: wa_exponential_to(w, held[i], p, v, t); break;
          case 4: wa_target_at(w, held[i], p, v, t, real(0, .05f)); break;
          case 5: wa_cancel(w, held[i], p, t); break;
          default: wa_cancel_hold(w, held[i], p, t);
        }
      }
    }
    if (step % 10 == 0) { wa_flush(w); wa_render(w, out, WA_QUANTUM); while (wa_next_ended(w) >= 0) {} }
  }
  while (count) { WaNode n = held[--count]; if (type[count] == WA_SOURCE || type[count] == WA_OSCILLATOR) wa_stop(w, n, 0); wa_disconnect(w, n, -1); wa_release(w, n); }
  wa_flush(w);
  int nodes = 1; unsigned lost;
  for (int i = 0; i < 4000 && nodes; i++) { wa_render(w, out, WA_QUANTUM); while (wa_next_ended(w) >= 0) {} wa_stats(w, &nodes, &lost); }
  printf("churn: %d nodes left, %u calls lost\n", nodes, lost);
  CHECK(!nodes && !lost);
  wa_buffer_drop(b); wa_free(w);
}
/* Cycles and instructions of this process: unlike time, they do not move with the clock speed. */
typedef struct { double cycles, instructions; } Work;
static Work work(void) {
#ifdef __APPLE__
  struct rusage_info_v4 r;
  proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r);
  return (Work){(double)r.ri_cycles, (double)r.ri_instructions};
#else
  return (Work){0};
#endif
}
/* Dead West's constant graph with exactly 12 sounds alive, all of them guns and voices. */
static void cost(int seconds) {
  eval("begin('voices')"); turn();
  float out[2 * WA_QUANTUM]; double spent = 0, playing = 0, worst = 0; Work all = {0}; const int quanta = 375 * seconds;
  for (int i = 0; i < quanta; i++) {
    playing += eval("keep(12)"); turn();
    double t = cpu(); wa_render(now, out, WA_QUANTUM); t = cpu() - t; spent += t; if (t > worst) worst = t;
    Work a = work(), b = work(); wa_render(now, out, WA_QUANTUM); Work c = work(); /* a to b is the cost of asking */
    all.cycles += c.cycles - b.cycles - (b.cycles - a.cycles); all.instructions += c.instructions - b.instructions - (b.instructions - a.instructions);
  }
  printf("{\"load\":%.6f,\"voices\":%.2f,\"worst_us\":%.1f,\"cycles\":%.0f,\"instructions\":%.0f}\n", spent * 375 / quanta, playing / quanta, worst * 1e6, all.cycles / quanta, all.instructions / quanta);
  eval("end()");
}
int main(int argc, char **argv) {
  CHECK(argc > 2);
  if (!strcmp(argv[1], "churn")) { seed = (uint32_t)atoi(argv[2]); churn(); return 0; }
  CHECK(argc > 4);
  script_open(argv[2], argv[3], argv[4]);
  if (!strcmp(argv[1], "cases")) cases(argc - 6, argv + 6, argv[5]);
  if (!strcmp(argv[1], "live")) live(argv[5], atof(argv[6]));
  if (!strcmp(argv[1], "api")) api();
  if (!strcmp(argv[1], "cost")) cost(argc > 5 ? atoi(argv[5]) : 20);
  script_close();
  return 0;
}
