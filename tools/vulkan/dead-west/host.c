#include "host.h"
#include "canvas.h"
#include "quick.h"
#include "heap.h"
#include "ahead.h"
#include "west.h"
#include "../game-kit/audio/wa_js.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zlib.h>

static WestHost H;
static JSRuntime *rt;
static JSContext *js;
static JSValue object;           /* `host` in platform.js */
static JSValue page;             /* `document` there */
static uint8_t *memory;          /* the engine's memory */
static JSValue memory_view;
static uint32_t view_pages;
enum { LIMIT_PAGES = 1024 };

#define FN(name) static JSValue name(JSContext *js, JSValueConst self, int argc, JSValueConst *argv)
FN(report) { const char *s = JS_ToCString(js, argv[0]); if (s) fprintf(stderr, "west: %s\n", s); JS_FreeCString(js, s); return JS_UNDEFINED; }
FN(wall_clock) { return JS_NewFloat64(js, H.epoch); }
FN(read_prefs) { const char *s = H.read_prefs ? H.read_prefs() : NULL; return s ? JS_NewString(js, s) : JS_NULL; }
FN(save_prefs) { const char *s = JS_ToCString(js, argv[0]); if (s && H.save_prefs) H.save_prefs(s); JS_FreeCString(js, s); return JS_UNDEFINED; }

/* ---- Pictures ---- */
#include "art.h" /* west_art[]: name, width, height, zlib bytes */
uint8_t *art_bytes(const char *name) {
  for (unsigned i = 0; i < sizeof west_art / sizeof *west_art; i++) {
    if (strcmp(name, west_art[i].name)) continue;
    uLongf bytes = (uLongf)west_art[i].w * west_art[i].h * 4;
    uint8_t *raw = malloc(bytes);
    if (raw && uncompress(raw, &bytes, west_art[i].data, west_art[i].end - west_art[i].data) == Z_OK) return raw;
    free(raw);
  }
  return NULL;
}
FN(decode_art) {
  const char *name = JS_ToCString(js, argv[0]);
  JSValue out = JS_EXCEPTION;
  uint8_t *raw = name ? art_bytes(name) : NULL;
  for (unsigned i = 0; raw && i < sizeof west_art / sizeof *west_art; i++) {
    if (strcmp(name, west_art[i].name)) continue;
    out = JS_NewArray(js);
    JS_SetPropertyUint32(js, out, 0, JS_NewInt32(js, west_art[i].w));
    JS_SetPropertyUint32(js, out, 1, JS_NewInt32(js, west_art[i].h));
    JS_SetPropertyUint32(js, out, 2, canvas_picture(js, west_art[i].w, west_art[i].h, raw));
  }
  free(raw);
  if (JS_IsException(out)) out = JS_ThrowTypeError(js, "picture %s", name ? name : "?");
  JS_FreeCString(js, name);
  return out;
}

/* revealMark(context, t, edge): the title as written up to time t. Same sums as
 * the script's loop, which visited 891,000 pixels each frame. */
FN(reveal_mark) {
  enum { W = 1100, H = 810, N = W * H };
  static float *when;
  static uint32_t *ink;
  double t = 0, edge = 1;
  JS_ToFloat64(js, &t, argv[1]);
  JS_ToFloat64(js, &edge, argv[2]);
  if (!when) {
    uint8_t *planes = art_bytes("marktime");
    ink = (uint32_t *)art_bytes("mark");
    when = malloc(N * sizeof *when);
    if (!planes || !ink || !when) return JS_ThrowOutOfMemory(js);
    for (int i = 0; i < N; i++) { uint32_t v = planes[i] | planes[N + i] << 8 | planes[2 * N + i] << 16 | (uint32_t)planes[3 * N + i] << 24; memcpy(&when[i], &v, 4); }
    free(planes);
  }
  return canvas_reveal(js, argv[0], W, H, ink, when, t, edge);
}

/* ---- The engine: the reference's own module, translated to C ---- */
static float real(JSContext *js, JSValueConst v) { double d = 0; JS_ToFloat64(js, &d, v); return (float)d; }
static uint32_t whole(JSContext *js, JSValueConst v) { int32_t i = 0; JS_ToInt32(js, &i, v); return (uint32_t)i; }
#define F(i) real(js, i < argc ? argv[i] : JS_UNDEFINED)
#define I(i) whole(js, i < argc ? argv[i] : JS_UNDEFINED)
#define RETURN_I32(x) return JS_NewInt32(js, (int32_t)(x))
#define RETURN_F32(x) return JS_NewFloat64(js, x)
#define RETURN_VOID(x) do { x; return JS_UNDEFINED; } while (0)
static JSValue call(JSContext *js, JSValueConst self, int argc, JSValueConst *argv, int which) {
  uint8_t *m = memory;
  (void)self;
  switch (which) {
#include "west_calls.h"
  }
  return JS_UNDEFINED;
}
static JSValue get_buffer(JSContext *js, JSValueConst self, int magic) {
  (void)self; (void)magic;
  uint32_t pages = W_STATE(memory)->pages;
  if (pages != view_pages) { /* as in the browser, growing detaches the old view */
    if (view_pages) { JS_DetachArrayBuffer(js, memory_view); JS_FreeValue(js, memory_view); }
    memory_view = JS_NewArrayBuffer(js, memory, (size_t)pages << 16, NULL, NULL, 0);
    view_pages = pages;
  }
  return JS_DupValue(js, memory_view);
}
FN(start_engine) {
  size_t bytes = ((size_t)LIMIT_PAGES << 16) + 65536;
  if (memory) munmap(memory - 65536, bytes);
  uint8_t *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p == MAP_FAILED) { memory = NULL; return JS_ThrowOutOfMemory(js); }
  memory = p + 65536;
  west_start(memory, LIMIT_PAGES);
  return JS_UNDEFINED;
}

/* ---- Sound ---- */
static WaBuffer *samples(const void *bytes, size_t n) { (void)bytes; (void)n; return ahead_take(A_SAMPLES); }
FN(sound_random) { return JS_NewFloat64(js, sounds_random()); }
static float *channel(JSContext *js, JSValueConst array, unsigned *n) {
  size_t offset = 0, bytes = 0, unit = 0, whole = 0;
  JSValue buffer = JS_GetTypedArrayBuffer(js, array, &offset, &bytes, &unit);
  uint8_t *p = JS_IsException(buffer) ? NULL : JS_GetArrayBuffer(js, &whole, buffer);
  JS_FreeValue(js, buffer);
  *n = (unsigned)(bytes / sizeof(float));
  return p && unit == sizeof(float) ? (float *)(p + offset) : NULL;
}
static JSValue hand_over(JSContext *js, float *out, unsigned n, int take) {
  if (take < 0) return JS_ThrowRangeError(js, "no such sound");
  float *made = ahead_take(A_SOUNDS + take);
  if (!made) return JS_ThrowOutOfMemory(js);
  memcpy(out, made, n * sizeof *out);
  free(made); /* the script keeps its copy */
  return JS_UNDEFINED;
}
/* windNoise(samples), throatTake(samples, name, take), markTake(samples, slot, shell, take): sounds.h */
FN(wind_noise) {
  unsigned n;
  float *out = channel(js, argv[0], &n);
  if (!out) return JS_EXCEPTION;
  sounds_wind(out, n);
  return JS_UNDEFINED;
}
FN(throat_take) {
  unsigned n;
  float *out = channel(js, argv[0], &n);
  const char *name = out ? JS_ToCString(js, argv[1]) : NULL;
  if (!name) return JS_EXCEPTION;
  int i = sounds_throat(name, (int)whole(js, argv[2]), n);
  JS_FreeCString(js, name);
  return hand_over(js, out, n, i);
}
FN(mark_take) {
  unsigned n;
  float *out = channel(js, argv[0], &n);
  if (!out) return JS_EXCEPTION;
  return hand_over(js, out, n, sounds_mark((int)whole(js, argv[1]), (int)whole(js, argv[2]), (int)whole(js, argv[3]), n));
}

/* ---- Running ---- */
static int failed(JSValue v) {
  int bad = JS_IsException(v);
  if (bad) {
    JSValue e = JS_GetException(js), stack = JS_GetPropertyStr(js, e, "stack");
    const char *a = JS_ToCString(js, e), *b = JS_ToCString(js, stack);
    fprintf(stderr, "west: %s\n%s\n", a ? a : "?", b ? b : "");
    JS_FreeCString(js, a); JS_FreeCString(js, b); JS_FreeValue(js, stack); JS_FreeValue(js, e);
  }
  JS_FreeValue(js, v);
  return bad;
}
static int jobs(void) {
  JSContext *c;
  int n;
  while ((n = JS_ExecutePendingJob(rt, &c)) > 0) {}
  return n < 0 ? failed(JS_EXCEPTION) : 0;
}
static int method(const char *name, int argc, JSValue *argv) {
  JSValue f = JS_GetPropertyStr(js, object, name);
  int bad = failed(JS_Call(js, f, object, argc, (JSValueConst *)argv));
  JS_FreeValue(js, f);
  for (int i = 0; i < argc; i++) JS_FreeValue(js, argv[i]);
  return bad || jobs();
}
extern const char west_platform[], west_game[];
static int run(const char *text, const char *name) { return failed(JS_Eval(js, text, strlen(text), name, JS_EVAL_TYPE_GLOBAL)) || jobs(); }
int west_open(const WestHost *host) {
  H = *host;
  rt = JS_NewRuntime2(&script_heap, NULL);
  js = rt ? JS_NewContext(rt) : NULL;
  if (!js) return -1;
  JS_SetMaxStackSize(rt, 512 * 1024);
  JSValue g = JS_GetGlobalObject(js), engine = JS_NewObject(js), mem = JS_NewObject(js);
  canvas_init(js, g);
  wa_decode_buffer = samples; wa_js_opened = H.sound_opened; wa_js_closed = H.sound_closed;
  wa_js_init(js, g);
  ahead_open();
  sounds_seed((uint32_t)(int64_t)H.epoch); /* wallClock() >>> 0 */
#define GLOBAL(name, f, n) JS_SetPropertyStr(js, g, name, JS_NewCFunction(js, f, name, n))
  GLOBAL("report", report, 1); GLOBAL("wallClock", wall_clock, 0); GLOBAL("readPrefs", read_prefs, 1); GLOBAL("savePrefs", save_prefs, 1);
  GLOBAL("decodeArt", decode_art, 1); GLOBAL("revealMark", reveal_mark, 3); GLOBAL("startEngine", start_engine, 0);
  GLOBAL("soundRandom", sound_random, 0); GLOBAL("windNoise", wind_noise, 1); GLOBAL("throatTake", throat_take, 3); GLOBAL("markTake", mark_take, 4);
  for (int i = 0; i < WEST_CALLS; i++) JS_SetPropertyStr(js, engine, west_call_names[i], JS_NewCFunctionMagic(js, call, west_call_names[i], 9, JS_CFUNC_generic_magic, i));
  static const JSCFunctionListEntry buffer[] = {JS_CGETSET_MAGIC_DEF("buffer", get_buffer, NULL, 0)};
  JS_SetPropertyFunctionList(js, mem, buffer, 1);
  JS_SetPropertyStr(js, engine, "memory", mem);
  JS_SetPropertyStr(js, g, "engine", engine);
  int bad = run(west_platform, "platform.js") || (H.extra && run(H.extra, "test.js")) || run(west_game, "game.js");
  object = JS_GetPropertyStr(js, g, "host");
  page = JS_GetPropertyStr(js, g, "document");
  JS_FreeValue(js, g);
  return bad;
}
static int finger; /* on the glass */
void west_touch(const char *kind, float x, float y) {
  if (!strcmp(kind, "down")) finger = 1;
  else if (strcmp(kind, "move")) finger = 0;
  method("touch", 3, (JSValue[]){JS_NewString(js, kind), JS_NewFloat64(js, x), JS_NewFloat64(js, y)});
}
void west_blur(void) { finger = 0; method("blur", 0, NULL); }
void west_hide(int hidden) { method("hide", 1, (JSValue[]){JS_NewBool(js, hidden)}); }
int west_step(double now) {
  canvas_frame();
  if (method("step", 1, (JSValue[]){JS_NewFloat64(js, now)})) return -1;
  wa_js_poll(js);
  if (jobs()) return -1;
  JSValue state = JS_GetPropertyStr(js, page, "lastState");
  const char *mode = JS_ToCString(js, state);
  int grey = !mode || strcmp(mode, "play") != 0;
  /* What a ride or a title leaves behind is mostly pictures, which the script does
   * not count: collect it once in every menu, in the frame after it opens. */
  static char last[8];
  static int collect;
  if (collect) { collect = 0; JS_RunGC(rt); }
  if (mode && strncmp(last, mode, sizeof last - 1)) { strncpy(last, mode, sizeof last - 1); collect = grey; }
  /* A ride's seed is Date.now() at the touch that begins it, and the script's clock stands still between two steps. */
  const int button = mode && (!strcmp(mode, "title") || !strcmp(mode, "lost") || !strcmp(mode, "won"));
  canvas_coming(finger && button, (uint32_t)(int64_t)floor(H.epoch + now));
  JS_FreeCString(js, mode);
  JS_FreeValue(js, state);
  return canvas_finish(grey);
}
char *west_eval(const char *script) {
  JSValue v = JS_Eval(js, script, strlen(script), "eval", JS_EVAL_TYPE_GLOBAL);
  const char *s = JS_IsException(v) ? NULL : JS_ToCString(js, v);
  char *out = strdup(s ? s : "?");
  if (s) JS_FreeCString(js, s);
  if (JS_IsException(v)) failed(v); else JS_FreeValue(js, v);
  return out;
}
void west_free(char *s) { free(s); }
