/* /dev/violet/audio takes 48 kHz s16 frames into a 341 ms ring that it shares
 * with other apps, and does not say how full it is. Waiting for it to fill would
 * add all 341 ms, so this thread works out from the clock what has been played
 * and keeps only `ahead` frames queued. The runtime joins a stream 20 ms ahead
 * of playback (runtime/open/pcmmix.rs), hence the default of 32 ms.
 * When the thread is kept from running for longer than that, the sound breaks up;
 * see `Queue` for what it does then.
 * Unproven: that the speaker and CLOCK_MONOTONIC agree over hours. */
#include "wa_out.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#ifdef WA_OUT_TEST /* lets a test hold the thread up */
int wa_test_render(Wa *, float *, int);
#define wa_render wa_test_render
#endif
enum { AUDIO_CONFIG = 0x5610, S16 = 1, BLOCK = 2 * WA_QUANTUM, MS = WA_RATE / 1000, MOST_EXTRA = 64 * MS, STEP = 4 * MS, CALM = 5 * WA_RATE };
struct WaOut {
  Wa *wa;
  pthread_t thread;
  int fd; unsigned usual;
  _Atomic int stop, paused, device;
  _Atomic uint64_t frames, busy, fastest, worst;
  _Atomic unsigned ahead;
  _Atomic unsigned underruns, errors;
};
static uint64_t now_ns(clockid_t clock) { struct timespec t; clock_gettime(clock, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static void rest(unsigned us) { nanosleep(&(struct timespec){0, us * 1000L}, NULL); }
static int16_t sample(float v) { v = v < -1 ? -1 : v > 1 ? 1 : v; return (int16_t)lrintf(v * 32767); }

/* How much to keep queued. A thread that ran out, or woke with under a quarter of
 * the usual amount left, is on a busy core and will be late again, so it keeps
 * more. It gives that back 4 ms at a time, each after 5 s in which the thinner
 * queue would have done. */
typedef struct { unsigned usual, ahead, least; uint64_t since; } Queue;
static void woke(Queue *q, unsigned left, int ran_out, uint64_t frame) {
  if (left < q->least) q->least = left;
  if (ran_out || left < q->usual / 4) q->ahead += ran_out ? 16 * MS : 8 * MS;
  else if (frame - q->since < CALM) return;
  else if (q->ahead > q->usual && q->least > q->usual / 4 + STEP) q->ahead -= STEP;
  if (q->ahead > q->usual + MOST_EXTRA) q->ahead = q->usual + MOST_EXTRA;
  if (q->ahead < q->usual) q->ahead = q->usual;
  q->least = ~0u; q->since = frame;
}
static void put(WaOut *o, const int16_t *pcm, unsigned frames) {
  const char *p = (const char *)pcm; size_t left = frames * 4u;
  for (int full = 0; left && o->fd >= 0 && full < 100;) {
    ssize_t n = write(o->fd, p, left);
    if (n > 0) { p += n; left -= (size_t)n; }
    else if (n < 0 && errno == EINTR) continue;
    else if (n == 0 || errno == EAGAIN) { full++; rest(2000); } /* another app has filled the ring */
    else { close(o->fd); o->fd = -1; atomic_store(&o->device, 0); atomic_fetch_add(&o->errors, 1); }
  }
}
/* A few ms of ramp, so stopping or starting mid-sound does not click. */
static void fade(int16_t *pcm, const float *last) {
  for (int i = 0; i < WA_QUANTUM; i++) { float g = 1 - (i + 1.f) / WA_QUANTUM; pcm[2 * i] = sample(last[0] * g); pcm[2 * i + 1] = sample(last[1] * g); }
}
static void *play(void *arg) {
  WaOut *o = arg;
  float mix[2 * BLOCK], last[2] = {0}; int16_t pcm[2 * BLOCK];
  uint64_t begin = 0, sent = 0, total = 0, fastest = UINT64_MAX; int playing = 0, slept = 0; unsigned blocks = 0;
  Queue queue = {o->usual, o->usual, ~0u, 0};
#ifdef __linux__
  pthread_setname_np(pthread_self(), "audio");
#endif
  while (!atomic_load(&o->stop)) {
    int quiet = atomic_load(&o->paused);
    if (quiet || wa_suspended(o->wa)) {
      if (playing) { fade(pcm, last); put(o, pcm, WA_QUANTUM); playing = 0; }
      if (!quiet) wa_render(o->wa, mix, WA_QUANTUM); /* suspended: takes in graph changes only */
      rest(10000);
      continue;
    }
    uint64_t t = now_ns(CLOCK_MONOTONIC);
    int rising = !playing;
    if (rising) { begin = t; sent = 0; playing = 1; }
    uint64_t heard = (t - begin) * 3 / 62500; /* ns to frames */
    if (heard > sent) { /* late: what was queued has run out, so start counting again */
      if (sent) atomic_fetch_add(&o->underruns, 1);
      if (sent) woke(&queue, 0, 1, total);
      begin = t; sent = heard = 0; rising = 1;
    } else if (slept && sent) woke(&queue, (unsigned)(sent - heard), 0, total);
    slept = 0;
    atomic_store(&o->ahead, queue.ahead);
    if (sent - heard >= queue.ahead) { rest(1000 + (unsigned)((sent - heard - queue.ahead) * 1000 / 48)); slept = 1; continue; }
    uint64_t cpu = now_ns(CLOCK_THREAD_CPUTIME_ID);
    int n = wa_render(o->wa, mix, BLOCK);
    cpu = now_ns(CLOCK_THREAD_CPUTIME_ID) - cpu;
    if (!n) continue;
    atomic_fetch_add(&o->busy, cpu);
    if (cpu > atomic_load(&o->worst)) atomic_store(&o->worst, cpu);
    if (cpu < fastest) fastest = cpu;
    if (++blocks % 8 == 0) { atomic_fetch_add(&o->fastest, 8 * fastest); fastest = UINT64_MAX; }
    if (rising) for (int i = 0; i < WA_QUANTUM; i++) { mix[2 * i] *= (float)i / WA_QUANTUM; mix[2 * i + 1] *= (float)i / WA_QUANTUM; }
    for (int i = 0; i < 2 * n; i++) pcm[i] = sample(mix[i]);
    last[0] = mix[2 * n - 2]; last[1] = mix[2 * n - 1];
    put(o, pcm, (unsigned)n);
    sent += (unsigned)n; total += (unsigned)n;
    atomic_fetch_add(&o->frames, (unsigned)n);
  }
  if (playing) { fade(pcm, last); put(o, pcm, WA_QUANTUM); }
  return NULL;
}
WaOut *wa_out_start(Wa *w, int latency_ms) {
  WaOut *o = calloc(1, sizeof *o);
  if (!o) return NULL;
  o->wa = w; o->usual = (unsigned)(latency_ms > 0 ? latency_ms : 32) * MS; atomic_store(&o->ahead, o->usual);
#ifdef WA_OUT_TEST /* a plain file stands in for the speaker */
  o->fd = open(getenv("WA_OUT_TEST") ? getenv("WA_OUT_TEST") : "/nowhere", O_WRONLY | O_CREAT | O_TRUNC, 0600);
#else
  const uint32_t config[4] = {WA_RATE, 2, S16, 0}; /* rate, channels, format, not in the background */
  o->fd = open("/dev/violet/audio", O_WRONLY | O_NONBLOCK);
  if (o->fd >= 0 && ioctl(o->fd, AUDIO_CONFIG, config) < 0) { close(o->fd); o->fd = -1; }
#endif
  atomic_store(&o->device, o->fd >= 0);
  if (pthread_create(&o->thread, NULL, play, o)) { if (o->fd >= 0) close(o->fd); free(o); return NULL; }
  return o;
}
void wa_out_pause(WaOut *o, int on) { atomic_store(&o->paused, on); }
WaOutStats wa_out_stats(const WaOut *o) {
  WaOutStats s = {atomic_load(&o->frames), atomic_load(&o->underruns), atomic_load(&o->errors), atomic_load(&o->device), 0, 0, (double)atomic_load(&o->worst) * 1e-6, (double)atomic_load(&o->ahead) / MS};
  if (s.frames) s.load = (double)atomic_load(&o->busy) * 48e-6 / (double)s.frames;
  if (s.frames >= 8 * BLOCK) s.undisturbed = (double)atomic_load(&o->fastest) * 48e-6 / (double)(s.frames / (8 * BLOCK) * (8 * BLOCK));
  return s;
}
void wa_out_stop(WaOut *o) {
  if (!o) return;
  atomic_store(&o->stop, 1);
  pthread_join(o->thread, NULL);
  if (o->fd >= 0) close(o->fd);
  free(o);
}
int wa_wav(const char *path, const float *x, unsigned frames) {
  uint32_t bytes = frames * 4, h[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 2u << 16 | 1, WA_RATE, WA_RATE * 4, 16u << 16 | 4, 0x61746164, bytes};
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  int bad = fwrite(h, sizeof h, 1, f) != 1;
  for (unsigned i = 0; i < 2 * frames && !bad; i++) { int16_t v = sample(x[i]); bad = fwrite(&v, 2, 1, f) != 1; }
  return fclose(f) || bad ? -1 : 0;
}
