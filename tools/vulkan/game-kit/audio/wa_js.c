#include "wa_js.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

int (*wa_decode)(const void *, size_t, float **, unsigned *, unsigned *, unsigned *);
WaBuffer *(*wa_decode_buffer)(const void *, size_t);
void (*wa_js_opened)(Wa *);
void (*wa_js_closed)(Wa *);

/* Script objects count their context and node here, not through script
 * references, so nothing forms a cycle and nodes go as soon as they are dropped. */
typedef struct Context {
  Wa *wa; int refs, closed, pending;
  JSValue playing[WA_NODES]; /* a started source stays alive until it has ended */
  struct Context *next;
} Context;
typedef struct { Context *c; WaNode id; int refs; WaType type; int kind, started, loop; double loop_start, loop_end; JSValue param[WA_PARAMS], buffer; } Node;
typedef struct { Node *node; int index; } Param;
typedef struct { WaBuffer *data; JSValue view[2]; } Buffer;
typedef struct Decode { uint8_t *bytes; size_t size; JSValue settle[2]; JSValue call[2]; struct Decode *next; } Decode;

static JSClassID context_class, node_class, param_class, buffer_class;
static Context *contexts;
static Decode *decodes;
static JSValue protos[WA_TYPES];

#define FN(name) static JSValue name(JSContext *js, JSValueConst self, int argc, JSValueConst *argv)
#define FNM(name) static JSValue name(JSContext *js, JSValueConst self, int argc, JSValueConst *argv, int magic)
#define ARG(i) ((i) < argc ? argv[i] : JS_UNDEFINED)
static JSValue bad_state(JSContext *js, const char *text) {
  JSValue e = JS_NewError(js);
  JS_SetPropertyStr(js, e, "name", JS_NewString(js, "InvalidStateError"));
  JS_SetPropertyStr(js, e, "message", JS_NewString(js, text));
  return JS_Throw(js, e);
}
static int number(JSContext *js, JSValueConst v, double *out) {
  if (JS_ToFloat64(js, out, v)) return -1;
  if (!isfinite(*out)) { JS_ThrowTypeError(js, "the number must be finite"); return -1; }
  return 0;
}
static int optional(JSContext *js, JSValueConst v, double *out) { return JS_IsUndefined(v) ? 0 : number(js, v, out); }
static JSValue settled(JSContext *js, int ok, JSValue value) {
  JSValue f[2], p = JS_NewPromiseCapability(js, f);
  JS_FreeValue(js, JS_Call(js, f[!ok], JS_UNDEFINED, 1, (JSValueConst *)&value));
  JS_FreeValue(js, f[0]); JS_FreeValue(js, f[1]); JS_FreeValue(js, value);
  return p;
}
static void call_handler(JSContext *js, JSValueConst on, const char *name, const char *type) {
  JSValue f = JS_GetPropertyStr(js, on, name);
  if (JS_IsFunction(js, f)) {
    JSValue event = JS_NewObject(js);
    JS_SetPropertyStr(js, event, "type", JS_NewString(js, type));
    JS_SetPropertyStr(js, event, "target", JS_DupValue(js, on));
    JSValue r = JS_Call(js, f, on, 1, (JSValueConst *)&event);
    if (JS_IsException(r)) JS_FreeValue(js, JS_GetException(js)); /* a page would only log it */
    JS_FreeValue(js, r); JS_FreeValue(js, event);
  }
  JS_FreeValue(js, f);
}

/* ---- Lifetimes ---- */
static void drop_context(Context *c) {
  if (--c->refs) return;
  for (Context **at = &contexts; *at; at = &(*at)->next) if (*at == c) { *at = c->next; break; }
  if (!c->closed && wa_js_closed) wa_js_closed(c->wa);
  wa_free(c->wa); free(c);
}
static void drop_node(Node *n) {
  if (--n->refs) return;
  wa_release(n->c->wa, n->id);
  drop_context(n->c); free(n);
}
static void free_context(JSRuntime *rt, JSValue v) {
  Context *c = JS_GetOpaque(v, context_class);
  if (!c) return;
  for (int i = 0; i < WA_NODES; i++) { JSValue p = c->playing[i]; c->playing[i] = JS_UNDEFINED; JS_FreeValueRT(rt, p); }
  drop_context(c);
}
static void free_node(JSRuntime *rt, JSValue v) {
  Node *n = JS_GetOpaque(v, node_class);
  if (!n) return;
  for (int i = 0; i < WA_PARAMS; i++) JS_FreeValueRT(rt, n->param[i]);
  JS_FreeValueRT(rt, n->buffer);
  n->buffer = JS_UNDEFINED;
  drop_node(n);
}
static void mark_context(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) {
  Context *c = JS_GetOpaque(v, context_class);
  if (c) for (int i = 0; i < WA_NODES; i++) JS_MarkValue(rt, c->playing[i], mark);
}
static void mark_node(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) {
  Node *n = JS_GetOpaque(v, node_class);
  if (!n) return;
  for (int i = 0; i < WA_PARAMS; i++) JS_MarkValue(rt, n->param[i], mark);
  JS_MarkValue(rt, n->buffer, mark);
}
static void free_param(JSRuntime *rt, JSValue v) { (void)rt; Param *p = JS_GetOpaque(v, param_class); if (p) { drop_node(p->node); free(p); } }
static void free_buffer(JSRuntime *rt, JSValue v) {
  Buffer *b = JS_GetOpaque(v, buffer_class);
  if (!b) return;
  JS_FreeValueRT(rt, b->view[0]); JS_FreeValueRT(rt, b->view[1]);
  wa_buffer_drop(b->data); free(b);
}
static void mark_buffer(JSRuntime *rt, JSValueConst v, JS_MarkFunc *mark) {
  Buffer *b = JS_GetOpaque(v, buffer_class);
  if (b) { JS_MarkValue(rt, b->view[0], mark); JS_MarkValue(rt, b->view[1], mark); }
}
static void drop_view(JSRuntime *rt, void *data, void *bytes) { (void)rt; (void)bytes; wa_buffer_drop(data); }

/* ---- AudioParam ---- */
#define PARAM Param *p = JS_GetOpaque2(js, self, param_class); if (!p) return JS_EXCEPTION; Wa *w = p->node->c->wa; WaNode id = p->node->id; (void)w; (void)id
static JSValue param_get(JSContext *js, JSValueConst self, int which) {
  PARAM;
  float v[4]; wa_param_range(p->node->type, p->index, &v[1], &v[2], &v[3]);
  v[0] = which ? 0 : wa_get(w, id, p->index);
  return JS_NewFloat64(js, v[which]);
}
static JSValue param_set(JSContext *js, JSValueConst self, JSValueConst value) {
  PARAM; double v;
  if (number(js, value, &v)) return JS_EXCEPTION;
  wa_set(w, id, p->index, (float)v);
  return JS_UNDEFINED;
}
FNM(param_event) {
  PARAM; double v = 0, t = 0, tau = 0;
  int cancel = magic >= 4;
  if ((!cancel && number(js, ARG(0), &v)) || number(js, ARG(!cancel), &t) || (magic == 3 && number(js, ARG(2), &tau))) return JS_EXCEPTION;
  if (t < 0 || tau < 0) return JS_ThrowRangeError(js, "the time must not be negative");
  if (magic == 2 && (float)v == 0) return JS_ThrowRangeError(js, "an exponential ramp cannot reach 0");
  switch (magic) {
    case 0: wa_set_at(w, id, p->index, (float)v, t); break;
    case 1: wa_linear_to(w, id, p->index, (float)v, t); break;
    case 2: wa_exponential_to(w, id, p->index, (float)v, t); break;
    case 3: wa_target_at(w, id, p->index, (float)v, t, tau); break;
    case 4: wa_cancel(w, id, p->index, t); break;
    default: wa_cancel_hold(w, id, p->index, t);
  }
  return JS_DupValue(js, self);
}
static const JSCFunctionListEntry param_props[] = {
  JS_CGETSET_MAGIC_DEF("defaultValue", param_get, NULL, 1),
  JS_CGETSET_MAGIC_DEF("minValue", param_get, NULL, 2),
  JS_CGETSET_MAGIC_DEF("maxValue", param_get, NULL, 3),
  JS_CFUNC_MAGIC_DEF("setValueAtTime", 2, param_event, 0),
  JS_CFUNC_MAGIC_DEF("linearRampToValueAtTime", 2, param_event, 1),
  JS_CFUNC_MAGIC_DEF("exponentialRampToValueAtTime", 2, param_event, 2),
  JS_CFUNC_MAGIC_DEF("setTargetAtTime", 3, param_event, 3),
  JS_CFUNC_MAGIC_DEF("cancelScheduledValues", 1, param_event, 4),
  JS_CFUNC_MAGIC_DEF("cancelAndHoldAtTime", 1, param_event, 5),
};
static JSValue param_value(JSContext *js, JSValueConst self) { return param_get(js, self, 0); }
static const JSCFunctionListEntry param_value_prop[] = {JS_CGETSET_DEF("value", param_value, param_set)};

/* ---- AudioBuffer ---- */
static JSValue new_buffer(JSContext *js, WaBuffer *data) { /* takes over the reference */
  Buffer *b = data ? calloc(1, sizeof *b) : NULL;
  if (!b) { wa_buffer_drop(data); return JS_ThrowOutOfMemory(js); }
  b->data = data; b->view[0] = b->view[1] = JS_UNDEFINED;
  JSValue v = JS_NewObjectClass(js, (int)buffer_class);
  JS_SetOpaque(v, b);
  return v;
}
#define BUFFER Buffer *b = JS_GetOpaque2(js, self, buffer_class); if (!b) return JS_EXCEPTION
static JSValue buffer_get(JSContext *js, JSValueConst self, int which) {
  BUFFER; WaBuffer *d = b->data;
  return JS_NewFloat64(js, which == 0 ? d->channels : which == 1 ? d->frames : which == 2 ? d->rate : (double)d->frames / d->rate);
}
FN(buffer_channel) {
  BUFFER; int32_t c = 0;
  if (JS_ToInt32(js, &c, ARG(0))) return JS_EXCEPTION;
  if (c < 0 || c >= (int)b->data->channels) return JS_ThrowRangeError(js, "no channel %d", c);
  if (JS_IsUndefined(b->view[c])) { /* the same array each time, over the engine's own samples */
    atomic_fetch_add(&b->data->refs, 1);
    JSValue bytes = JS_NewArrayBuffer(js, (uint8_t *)wa_channel(b->data, (unsigned)c), b->data->frames * sizeof(float), drop_view, b->data, 0);
    if (JS_IsException(bytes)) return bytes;
    b->view[c] = JS_NewTypedArray(js, 3, (JSValueConst[]){bytes, JS_UNDEFINED, JS_UNDEFINED}, JS_TYPED_ARRAY_FLOAT32); /* it reads all three */
    JS_FreeValue(js, bytes);
    if (JS_IsException(b->view[c])) { b->view[c] = JS_UNDEFINED; return JS_EXCEPTION; }
  }
  return JS_DupValue(js, b->view[c]);
}
FNM(buffer_copy) { /* copyToChannel(array, channel, start) and copyFromChannel */
  BUFFER; int32_t c = 0, start = 0; size_t at, bytes, each, size;
  if (JS_ToInt32(js, &c, ARG(1)) || JS_ToInt32(js, &start, ARG(2))) return JS_EXCEPTION;
  if (c < 0 || c >= (int)b->data->channels || start < 0) return JS_ThrowRangeError(js, "no channel %d", c);
  JSValue whole = JS_GetTypedArrayBuffer(js, ARG(0), &at, &bytes, &each);
  if (JS_IsException(whole)) return whole;
  uint8_t *p = JS_GetArrayBuffer(js, &size, whole);
  if (p && each == sizeof(float) && (unsigned)start < b->data->frames) {
    size_t n = bytes / each, room = b->data->frames - (unsigned)start;
    float *d = wa_channel(b->data, (unsigned)c) + start;
    if (n > room) n = room;
    if (magic) memmove(p + at, d, n * each); else memmove(d, p + at, n * each);
  }
  JS_FreeValue(js, whole);
  return p ? JS_UNDEFINED : JS_EXCEPTION;
}
static const JSCFunctionListEntry buffer_props[] = {
  JS_CGETSET_MAGIC_DEF("numberOfChannels", buffer_get, NULL, 0),
  JS_CGETSET_MAGIC_DEF("length", buffer_get, NULL, 1),
  JS_CGETSET_MAGIC_DEF("sampleRate", buffer_get, NULL, 2),
  JS_CGETSET_MAGIC_DEF("duration", buffer_get, NULL, 3),
  JS_CFUNC_DEF("getChannelData", 1, buffer_channel),
  JS_CFUNC_MAGIC_DEF("copyToChannel", 2, buffer_copy, 0),
  JS_CFUNC_MAGIC_DEF("copyFromChannel", 2, buffer_copy, 1),
};

/* ---- AudioNode ---- */
#define NODE Node *n = JS_GetOpaque2(js, self, node_class); if (!n) return JS_EXCEPTION; Wa *w = n->c->wa
static JSValue new_node(JSContext *js, Context *c, WaType type, double most) {
  Node *n = calloc(1, sizeof *n);
  if (!n) return JS_ThrowOutOfMemory(js);
  n->id = type == WA_DESTINATION ? 0 : wa_create(c->wa, type, most);
  if (n->id < 0) { free(n); return bad_state(js, "too many audio nodes"); }
  n->c = c; n->type = type; n->refs = 1; n->buffer = JS_NULL; c->refs++;
  for (int i = 0; i < WA_PARAMS; i++) n->param[i] = JS_UNDEFINED;
  JSValue v = JS_NewObjectProtoClass(js, protos[type], node_class);
  if (JS_IsException(v)) { drop_node(n); return v; }
  JS_SetOpaque(v, n);
  return v;
}
static JSValue node_param(JSContext *js, JSValueConst self, int which) {
  NODE; (void)w;
  if (JS_IsUndefined(n->param[which])) {
    Param *p = malloc(sizeof *p);
    if (!p) return JS_ThrowOutOfMemory(js);
    *p = (Param){n, which}; n->refs++;
    n->param[which] = JS_NewObjectClass(js, (int)param_class);
    JS_SetOpaque(n->param[which], p);
  }
  return JS_DupValue(js, n->param[which]);
}
FN(node_connect) {
  NODE;
  Node *to = JS_GetOpaque(ARG(0), node_class); Param *p = JS_GetOpaque(ARG(0), param_class);
  if (!to && !p) return JS_ThrowTypeError(js, "connect needs a node or a parameter");
  if ((to ? to->c : p->node->c) != n->c) return bad_state(js, "the nodes belong to different contexts");
  if (p) { wa_connect_param(w, n->id, p->node->id, p->index); return JS_UNDEFINED; }
  wa_connect(w, n->id, to->id);
  return JS_DupValue(js, argv[0]);
}
FN(node_disconnect) {
  NODE; Node *to = JS_GetOpaque(ARG(0), node_class); Param *p = JS_GetOpaque(ARG(0), param_class);
  wa_disconnect(w, n->id, to ? to->id : p ? p->node->id : -1);
  return JS_UNDEFINED;
}
static const char *const KINDS[2][9] = {
  {"lowpass", "highpass", "bandpass", "lowshelf", "highshelf", "peaking", "notch", "allpass"},
  {"sine", "square", "sawtooth", "triangle"},
};
static JSValue node_type(JSContext *js, JSValueConst self) { NODE; (void)w; return JS_NewString(js, KINDS[n->type == WA_OSCILLATOR][n->kind]); }
static JSValue set_type(JSContext *js, JSValueConst self, JSValueConst value) {
  NODE;
  const char *s = JS_ToCString(js, value);
  if (!s) return JS_EXCEPTION;
  const char *const *k = KINDS[n->type == WA_OSCILLATOR];
  for (int i = 0; k[i]; i++) if (!strcmp(s, k[i])) { n->kind = i; wa_kind(w, n->id, i); }
  JS_FreeCString(js, s); /* an unknown name is ignored, as in a page */
  return JS_UNDEFINED;
}
static JSValue source_get(JSContext *js, JSValueConst self, int which) {
  NODE; (void)w;
  return which == 0 ? JS_NewBool(js, n->loop) : which == 1 ? JS_NewFloat64(js, n->loop_start) : which == 2 ? JS_NewFloat64(js, n->loop_end) : JS_DupValue(js, n->buffer);
}
static JSValue source_set(JSContext *js, JSValueConst self, JSValueConst value, int which) {
  NODE; double v = 0;
  if (which == 3) {
    if (JS_IsNull(value)) return JS_UNDEFINED;
    Buffer *b = JS_GetOpaque2(js, value, buffer_class);
    if (!b) return JS_EXCEPTION;
    if (!JS_IsNull(n->buffer)) return bad_state(js, "the buffer is already set");
    n->buffer = JS_DupValue(js, value);
    wa_set_buffer(w, n->id, b->data);
    return JS_UNDEFINED;
  }
  if (which == 0) n->loop = JS_ToBool(js, value);
  else { if (number(js, value, &v)) return JS_EXCEPTION; *(which == 1 ? &n->loop_start : &n->loop_end) = v; }
  wa_loop(w, n->id, n->loop, n->loop_start, n->loop_end);
  return JS_UNDEFINED;
}
FN(source_start) {
  NODE; double when = 0, offset = 0, length = -1;
  if (optional(js, ARG(0), &when) || optional(js, ARG(1), &offset) || optional(js, ARG(2), &length)) return JS_EXCEPTION;
  if (when < 0 || offset < 0 || (argc > 2 && length < 0 && !JS_IsUndefined(argv[2]))) return JS_ThrowRangeError(js, "the time must not be negative");
  if (n->started) return bad_state(js, "cannot start twice");
  n->started = 1;
  n->c->playing[n->id] = JS_DupValue(js, self);
  wa_start(w, n->id, when, offset, length);
  return JS_UNDEFINED;
}
FN(source_stop) {
  NODE; double when = 0;
  if (optional(js, ARG(0), &when)) return JS_EXCEPTION;
  if (!n->started) return bad_state(js, "cannot stop before start");
  if (when < 0) return JS_ThrowRangeError(js, "the time must not be negative");
  wa_stop(w, n->id, when);
  return JS_UNDEFINED;
}
static JSValue node_reduction(JSContext *js, JSValueConst self) { NODE; return JS_NewFloat64(js, wa_reduction(w, n->id)); }
#define P(name, i) JS_CGETSET_MAGIC_DEF(name, node_param, NULL, i)
static const JSCFunctionListEntry node_props[] = {JS_CFUNC_DEF("connect", 1, node_connect), JS_CFUNC_DEF("disconnect", 0, node_disconnect)};
static const JSCFunctionListEntry gain_props[] = {P("gain", 0)}, delay_props[] = {P("delayTime", 0)}, pan_props[] = {P("pan", 0)};
static const JSCFunctionListEntry biquad_props[] = {P("frequency", 0), P("detune", 1), P("Q", 2), P("gain", 3), JS_CGETSET_DEF("type", node_type, set_type)};
static const JSCFunctionListEntry osc_props[] = {P("frequency", 0), P("detune", 1), JS_CGETSET_DEF("type", node_type, set_type), JS_CFUNC_DEF("start", 0, source_start), JS_CFUNC_DEF("stop", 0, source_stop)};
static const JSCFunctionListEntry source_props[] = {
  P("playbackRate", 0), P("detune", 1), JS_CFUNC_DEF("start", 0, source_start), JS_CFUNC_DEF("stop", 0, source_stop),
  JS_CGETSET_MAGIC_DEF("loop", source_get, source_set, 0), JS_CGETSET_MAGIC_DEF("loopStart", source_get, source_set, 1),
  JS_CGETSET_MAGIC_DEF("loopEnd", source_get, source_set, 2), JS_CGETSET_MAGIC_DEF("buffer", source_get, source_set, 3),
};
static const JSCFunctionListEntry comp_props[] = {P("threshold", 0), P("knee", 1), P("ratio", 2), P("attack", 3), P("release", 4), JS_CGETSET_DEF("reduction", node_reduction, NULL)};
#define COUNT(a) (int)(sizeof(a) / sizeof *(a))
static const struct { const JSCFunctionListEntry *list; int count; } TYPE_PROPS[WA_TYPES] = {
  [WA_GAIN] = {gain_props, COUNT(gain_props)}, [WA_BIQUAD] = {biquad_props, COUNT(biquad_props)}, [WA_OSCILLATOR] = {osc_props, COUNT(osc_props)},
  [WA_DELAY] = {delay_props, COUNT(delay_props)}, [WA_PANNER] = {pan_props, COUNT(pan_props)}, [WA_SOURCE] = {source_props, COUNT(source_props)},
  [WA_COMPRESSOR] = {comp_props, COUNT(comp_props)},
};

/* ---- AudioContext ---- */
#define CONTEXT Context *c = JS_GetOpaque2(js, self, context_class); if (!c) return JS_EXCEPTION
FNM(context_new) { /* magic 1: OfflineAudioContext, for decoding and buffers */
  JSValue proto = JS_GetPropertyStr(js, self, "prototype");
  Context *c = calloc(1, sizeof *c);
  Wa *w = c ? wa_new() : NULL;
  (void)argc; (void)argv;
  if (!w) { free(c); JS_FreeValue(js, proto); return JS_ThrowOutOfMemory(js); }
  c->wa = w; c->refs = 1; c->closed = magic;
  for (int i = 0; i < WA_NODES; i++) c->playing[i] = JS_UNDEFINED;
  JSValue v = JS_NewObjectProtoClass(js, proto, context_class);
  JS_FreeValue(js, proto);
  c->next = contexts; contexts = c;
  if (JS_IsException(v)) { drop_context(c); return v; }
  JS_SetOpaque(v, c);
  if (!magic && wa_js_opened) wa_js_opened(w);
  return v;
}
static JSValue context_get(JSContext *js, JSValueConst self, int which) {
  CONTEXT;
  switch (which) {
    case 0: return JS_NewFloat64(js, wa_time(c->wa));
    case 1: return JS_NewFloat64(js, WA_RATE);
    case 2: return JS_NewString(js, c->closed ? "closed" : wa_suspended(c->wa) ? "suspended" : "running");
    case 3: return new_node(js, c, WA_DESTINATION, 0);
    default: return JS_NewFloat64(js, (double)WA_QUANTUM / WA_RATE);
  }
}
FNM(context_create) {
  CONTEXT; double most = 1;
  if (magic == WA_DELAY) {
    if (optional(js, ARG(0), &most)) return JS_EXCEPTION;
    if (most <= 0 || most >= 180) return JS_ThrowRangeError(js, "the longest delay must be between 0 and 180 seconds");
  }
  return new_node(js, c, (WaType)magic, most);
}
FN(context_buffer) {
  CONTEXT; double channels, frames, rate; (void)c;
  if (number(js, ARG(0), &channels) || number(js, ARG(1), &frames) || number(js, ARG(2), &rate)) return JS_EXCEPTION;
  if (channels < 1 || channels > 2 || frames < 1 || frames > 1 << 28 || rate < 3000 || rate > 768000) return JS_ThrowRangeError(js, "unsupported buffer: %g x %g at %g Hz", channels, frames, rate);
  return new_buffer(js, wa_buffer((unsigned)channels, (unsigned)frames, (unsigned)rate));
}
FNM(context_state) { /* 0 resume, 1 suspend, 2 close */
  CONTEXT;
  if (c->closed) { JSValue e = bad_state(js, "the context is closed"); (void)e; return settled(js, 0, JS_GetException(js)); }
  (void)argc; (void)argv;
  int changed = magic == 2 || wa_suspended(c->wa) != magic;
  wa_flush(c->wa);
  if (magic < 2) wa_suspend(c->wa, magic);
  else {
    c->closed = 1;
    if (wa_js_closed) wa_js_closed(c->wa);
    for (int i = 0; i < WA_NODES; i++) { JSValue v = c->playing[i]; c->playing[i] = JS_UNDEFINED; JS_FreeValue(js, v); }
  }
  if (changed) call_handler(js, self, "onstatechange", "statechange");
  return settled(js, 1, JS_UNDEFINED);
}
FN(context_decode) { /* done in wa_js_poll, so the call itself is quick */
  CONTEXT; size_t size; (void)c;
  uint8_t *bytes = JS_GetArrayBuffer(js, &size, ARG(0));
  if (!bytes) return settled(js, 0, JS_GetException(js));
  Decode *d = calloc(1, sizeof *d);
  if (d) d->bytes = malloc(size + 1);
  if (!d || !d->bytes) { free(d); return JS_ThrowOutOfMemory(js); }
  memcpy(d->bytes, bytes, size); d->size = size;
  JS_DetachArrayBuffer(js, argv[0]);
  JSValue promise = JS_NewPromiseCapability(js, d->settle);
  for (int i = 0; i < 2; i++) d->call[i] = JS_DupValue(js, ARG(i + 1));
  Decode **at = &decodes;
  while (*at) at = &(*at)->next;
  *at = d;
  return promise;
}
static const JSCFunctionListEntry context_props[] = {
  JS_CGETSET_MAGIC_DEF("currentTime", context_get, NULL, 0), JS_CGETSET_MAGIC_DEF("sampleRate", context_get, NULL, 1),
  JS_CGETSET_MAGIC_DEF("state", context_get, NULL, 2), JS_CGETSET_MAGIC_DEF("destination", context_get, NULL, 3),
  JS_CGETSET_MAGIC_DEF("baseLatency", context_get, NULL, 4), JS_CGETSET_MAGIC_DEF("outputLatency", context_get, NULL, 4),
  JS_CFUNC_MAGIC_DEF("createGain", 0, context_create, WA_GAIN), JS_CFUNC_MAGIC_DEF("createBiquadFilter", 0, context_create, WA_BIQUAD),
  JS_CFUNC_MAGIC_DEF("createOscillator", 0, context_create, WA_OSCILLATOR), JS_CFUNC_MAGIC_DEF("createDelay", 0, context_create, WA_DELAY),
  JS_CFUNC_MAGIC_DEF("createStereoPanner", 0, context_create, WA_PANNER), JS_CFUNC_MAGIC_DEF("createBufferSource", 0, context_create, WA_SOURCE),
  JS_CFUNC_MAGIC_DEF("createDynamicsCompressor", 0, context_create, WA_COMPRESSOR),
  JS_CFUNC_DEF("createBuffer", 3, context_buffer), JS_CFUNC_DEF("decodeAudioData", 1, context_decode),
  JS_CFUNC_MAGIC_DEF("resume", 0, context_state, 0), JS_CFUNC_MAGIC_DEF("suspend", 0, context_state, 1), JS_CFUNC_MAGIC_DEF("close", 0, context_state, 2),
};

/* A script processor is a queue of short buffers that wa_js_poll keeps two blocks ahead. */
static const char PROCESSOR[] =
  "(proto=>{const live=new Set();"
  "proto.createScriptProcessor=function(size,inputs,channels){"
  "const ctx=this,out=ctx.createGain();let next=0;out.bufferSize=size=size||2048;"
  "const pump=()=>{const now=ctx.currentTime;if(next<now)next=now;"
  "while(next<now+2*size/ctx.sampleRate){const b=ctx.createBuffer(channels||2,size,ctx.sampleRate),s=ctx.createBufferSource();"
  "if(out.onaudioprocess)out.onaudioprocess({outputBuffer:b,playbackTime:next,target:out});"
  "s.buffer=b;s.connect(out);s.start(next);next+=size/ctx.sampleRate}};"
  "const connect=out.connect,disconnect=out.disconnect;"
  "out.connect=function(to){live.add(pump);return connect.call(out,to)};"
  "out.disconnect=function(to){live.delete(pump);disconnect.call(out,to)};"
  "pump.context=ctx;return out};"
  "return()=>{for(const p of live)if(p.context.state==='closed')live.delete(p);else if(p.context.state==='running')p()}})";
static JSValue pump = JS_UNDEFINED;

void wa_js_init(JSContext *js, JSValueConst global) {
  JSRuntime *rt = JS_GetRuntime(js);
  static const JSClassDef defs[] = {
    {"AudioContext", .finalizer = free_context, .gc_mark = mark_context}, {"AudioNode", .finalizer = free_node, .gc_mark = mark_node},
    {"AudioParam", .finalizer = free_param}, {"AudioBuffer", .finalizer = free_buffer, .gc_mark = mark_buffer},
  };
  JSClassID *const ids[] = {&context_class, &node_class, &param_class, &buffer_class};
  for (int i = 0; i < 4; i++) { JS_NewClassID(ids[i]); JS_NewClass(rt, *ids[i], &defs[i]); }
  JSValue proto = JS_NewObject(js);
  JS_SetPropertyFunctionList(js, proto, param_props, COUNT(param_props));
  JS_SetPropertyFunctionList(js, proto, param_value_prop, COUNT(param_value_prop));
  JS_SetClassProto(js, param_class, proto);
  proto = JS_NewObject(js);
  JS_SetPropertyFunctionList(js, proto, buffer_props, COUNT(buffer_props));
  JS_SetClassProto(js, buffer_class, proto);
  proto = JS_NewObject(js);
  JS_SetPropertyFunctionList(js, proto, node_props, COUNT(node_props));
  for (int i = 0; i < WA_TYPES; i++) {
    protos[i] = JS_NewObjectProto(js, proto);
    if (TYPE_PROPS[i].list) JS_SetPropertyFunctionList(js, protos[i], TYPE_PROPS[i].list, TYPE_PROPS[i].count);
  }
  JS_SetClassProto(js, node_class, proto);
  for (int offline = 0; offline < 2; offline++) {
    const char *name = offline ? "OfflineAudioContext" : "AudioContext";
    proto = JS_NewObject(js);
    JS_SetPropertyFunctionList(js, proto, context_props, COUNT(context_props));
    JSValue make = JS_NewCFunctionMagic(js, context_new, name, 0, JS_CFUNC_constructor_magic, offline);
    JS_SetConstructor(js, make, proto);
    if (!offline) {
      JS_SetPropertyStr(js, global, "webkitAudioContext", JS_DupValue(js, make));
      JSValue f = JS_Eval(js, PROCESSOR, sizeof PROCESSOR - 1, "wa_js", JS_EVAL_TYPE_GLOBAL);
      pump = JS_Call(js, f, JS_UNDEFINED, 1, (JSValueConst *)&proto);
      JS_FreeValue(js, f);
    }
    JS_SetPropertyStr(js, global, name, make);
    if (offline) JS_FreeValue(js, proto); else JS_SetClassProto(js, context_class, proto);
  }
}
void wa_js_free(JSContext *js) {
  JS_FreeValue(js, pump); pump = JS_UNDEFINED;
  for (int i = 0; i < WA_TYPES; i++) { JS_FreeValue(js, protos[i]); protos[i] = JS_UNDEFINED; }
  for (Decode *d = decodes, *next; d; d = next) {
    next = d->next;
    for (int i = 0; i < 2; i++) { JS_FreeValue(js, d->settle[i]); JS_FreeValue(js, d->call[i]); }
    free(d->bytes); free(d);
  }
  decodes = NULL;
}

static void settle(JSContext *js, Decode *d) {
  float *pcm = NULL; unsigned frames = 0, channels = 0, rate = 0;
  JSValue v = JS_UNDEFINED; int ok = 0;
  WaBuffer *b = wa_decode_buffer ? wa_decode_buffer(d->bytes, d->size) : NULL;
  if (b || (wa_decode && !wa_decode(d->bytes, d->size, &pcm, &frames, &channels, &rate))) {
    if (!b) b = wa_buffer(channels, frames, rate);
    for (unsigned c = 0; b && c < channels; c++) { float *to = wa_channel(b, c); for (unsigned i = 0; i < frames; i++) to[i] = pcm[(size_t)i * channels + c]; }
    v = new_buffer(js, b);
    ok = !JS_IsException(v);
    if (!ok) JS_FreeValue(js, JS_GetException(js));
  }
  free(pcm);
  if (!ok) { v = JS_NewError(js); JS_SetPropertyStr(js, v, "name", JS_NewString(js, "EncodingError")); JS_SetPropertyStr(js, v, "message", JS_NewString(js, "Unable to decode audio data")); }
  JS_FreeValue(js, JS_Call(js, d->settle[!ok], JS_UNDEFINED, 1, (JSValueConst *)&v));
  if (JS_IsFunction(js, d->call[!ok])) JS_FreeValue(js, JS_Call(js, d->call[!ok], JS_UNDEFINED, 1, (JSValueConst *)&v));
  JS_FreeValue(js, v);
  for (int i = 0; i < 2; i++) { JS_FreeValue(js, d->settle[i]); JS_FreeValue(js, d->call[i]); }
  free(d->bytes); free(d);
}
void wa_js_poll(JSContext *js) {
  Decode *d = decodes; decodes = NULL;
  for (Decode *next; d; d = next) { next = d->next; settle(js, d); }
  JSValue r = JS_Call(js, pump, JS_UNDEFINED, 0, NULL);
  if (JS_IsException(r)) JS_FreeValue(js, JS_GetException(js));
  JS_FreeValue(js, r);
  for (Context *c = contexts, *next; c; c = next) {
    c->refs++; /* a handler may drop the last reference */
    for (WaNode n; (n = wa_next_ended(c->wa)) >= 0;) {
      JSValue v = c->playing[n]; c->playing[n] = JS_UNDEFINED;
      if (JS_IsObject(v)) {
        call_handler(js, v, "onended", "ended");
        /* The handler is usually a closure over its own source. Let go of it, so the
         * source and what it feeds are freed now and not at the next garbage collection. */
        JS_SetPropertyStr(js, v, "onended", JS_NULL);
      }
      JS_FreeValue(js, v);
    }
    wa_flush(c->wa);
    next = c->next;
    drop_context(c);
  }
}
