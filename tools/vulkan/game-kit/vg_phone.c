/* Phone client. It holds no Vulkan driver and builds no GPU commands: it loads
 * the signed recording, sends changed bytes for the six typed ranges and asks
 * the service to run it. One producer thread, one submit thread, two slots. */
#include "vg_heap.h"
#include "vg_app.h"
#include "vg_internal.h"
#include "display_phase.h"
#include "frame_queue.h"
#include "recorded.h"
#include "violet_gpu.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern const unsigned char vg_program[], vg_program_end[];

uint64_t vg_now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static int gpu = -1, screen = -1, started, latency_us = 2000;
static uint32_t target;
static uint64_t generation;
static VFQueue queue;
static VFPhase phase;
static uint64_t committed;
static struct { uint8_t *data[VG_RANGES]; VgDirty damage; } packets[2];
static int preparing = -1;

/* ---- Service calls ---- */
static int upload(uint32_t address, const void *data, uint32_t bytes) {
  struct { uint32_t target, address, bytes, reserved; uint64_t source; } r = {target, address, bytes, 0, (uintptr_t)data};
  return ioctl(gpu, 0xc018568cUL, &r);
}
static int attach(void) {
  if (gpu < 0 && (gpu = violet_gpu_open()) < 0) return -1;
#ifdef VG_FULL_SCREEN
  /* Only for the log: without it the system copies the same picture to the screen. */
  static int told;
  struct violet_gpu_caps caps;
  if (!told++ && !violet_gpu_get_caps(gpu, &caps)) fprintf(stderr, "vg: full screen, %s\n", caps.features & 1u << 5 ? "drawn straight to it" : "copied");
#endif
  /* During a hand-over the previous game may still hold the pool. */
  for (unsigned attempt = 0; violet_gpu_create_target(gpu, VG_W, VG_H, VIOLET_GPU_TARGET_HAS_DEPTH << 1, &target); attempt++) {
    if (errno != ENOMEM || attempt == 8) { target = 0; return -1; }
    nanosleep(&(struct timespec){0, 16000000}, NULL);
  }
  uint32_t bytes = (uint32_t)(vg_program_end - vg_program);
  if (upload(0, vg_program, bytes)) return -1;
  struct { char magic[8]; uint32_t bytes, reserved; } header = {{'V', 'K', 'M', '5', 'A', '6', '1', '0'}, bytes, 0};
  struct { uint32_t target, bytes; uint64_t data; } install = {target, sizeof header, (uintptr_t)&header};
  return ioctl(gpu, 0xc010568bUL, &install);
}
static void detach(void) {
  if (target && violet_gpu_destroy(gpu, target)) fprintf(stderr, "vg: release errno %d\n", errno);
  target = 0;
  if (gpu >= 0) close(gpu);
  gpu = -1;
}

/* ---- Submit thread ---- */
static uint64_t clock_us(void *c) { (void)c; return vg_now(); }
static int vsync(VFVsync *v) { return ioctl(screen, 0x5605, v); }
static int seal_packet(void *c, unsigned slot) {
  (void)c;
  /* Only this frame's changed bytes are sent, so only they need a stable copy. */
  for (unsigned r = 0; r < VG_RANGES; r++)
    for (unsigned i = 0; i < vg_frame_dirty.count[r]; i++) {
      VgSpan s = vg_frame_dirty.span[r][i];
      memcpy(packets[slot].data[r] + s.offset, vg_maps[r] + s.offset, s.end - s.offset);
    }
  packets[slot].damage = vg_frame_dirty;
  memset(&vg_frame_dirty, 0, sizeof vg_frame_dirty);
  return 0;
}
static void discard_packet(void *c, unsigned slot) { (void)c; (void)slot; }
static int submit_packet(void *c, unsigned slot, VioletFrameTiming *t) {
  (void)c;
  VFVsync v;
  if (vsync(&v)) return -1;
  pthread_mutex_lock(&queue.lock);
  int bad = vf_phase_commit(&phase, &v, vg_now());
  if (!bad) committed = t->sequence;
  pthread_mutex_unlock(&queue.lock);
  if (bad) return -1;
  uint64_t begin = vg_now();
  for (unsigned r = 0; r < VG_RANGES; r++) {
    for (unsigned i = 0; i < packets[slot].damage.count[r]; i++) {
      VgSpan s = packets[slot].damage.span[r][i];
      for (uint32_t at = s.offset; at < s.end;) {
        uint32_t bytes = s.end - at > (8u << 20) ? 8u << 20 : s.end - at;
        if (upload(vg_recorded_ranges[r] + at, packets[slot].data[r] + at, bytes)) {
          fprintf(stderr, "vg: range %u %x+%u refused, errno %d\n", r, at, bytes, errno);
          return errno == ENODEV ? -ENODEV : -1;
        }
        at += bytes;
      }
    }
  }

  uint64_t sent = vg_now();
  struct { uint32_t target, pipeline, push[16], fence, sample; } r = {target, 6, {0}, 0, 0};
  if (ioctl(gpu, 0xc050568aUL, &r)) { fprintf(stderr, "vg: submit errno %d\n", errno); return errno == ENODEV ? -ENODEV : -1; }
  t->upload_us = sent - begin;
  t->service_us = vg_now() - sent;
  t->fence = r.fence;
  t->service_sample = r.sample;
  return r.fence ? 0 : -1;
}
static int present_packet(void *c, unsigned y, VioletFrameTiming *t, VFToken *token) {
  (void)c;
  uint64_t begin = vg_now();
  for (;;) {
    if (vf_cancelled(token)) return 1;
    if (violet_gpu_present(gpu, target, y, VG_H) >= 0) return 0;
    if (errno == ENODEV) return -ENODEV;
    if (errno != EAGAIN || vg_now() - begin >= 100000) return -1;
    /* Both scanout buffers are busy: wait for the panel, then retry. */
    VFVsync v;
    if (vsync(&v)) return -1;
    uint64_t now = vg_now(), next = v.start_us + v.period_us;
    if (v.period_us < 1000 || v.period_us > 100000 || v.start_us > now) return -1;
    if (next <= now) next += ((now - next) / v.period_us + 1) * v.period_us;
    t->present_retries++;
    int wait = vf_wait_until(token, next);
    if (wait) return wait;
  }
}
static int wait_phase(void *c, VioletFrameTiming *t, VFToken *token) {
  (void)c;
  VFVsync v;
  uint64_t begin = vg_now(), deadline;
  if (vsync(&v)) return -1;
  pthread_mutex_lock(&queue.lock);
  VFPhase p = phase;
  pthread_mutex_unlock(&queue.lock);
  if (vf_phase_deadline(&p, &v, vg_now(), &deadline)) return -1;
  t->phase_deadline = deadline;
  int result = vf_wait_until(token, deadline);
  t->phase_wait_us = vg_now() - begin;
  return result;
}

/* ---- Producer ---- */
static int start(void) {
  if (started) return 0;
  if (!target && attach()) { int e = errno; detach(); errno = e; return -1; }
  memset(&phase, 0, sizeof phase);
  committed = 0;
  /* A new target holds nothing yet, so the first packet sends every byte. */
  for (unsigned r = 0; r < VG_RANGES; r++) vg_dirty(r, 0, vg_range_bytes(r));
  VFOps ops = {NULL, clock_us, seal_packet, submit_packet, present_packet, wait_phase, discard_packet};
  if (vf_init(&queue, &ops, ++generation)) return -1;
  started = 1;
  return 0;
}
static void stop(void) {
  if (started) {
    if (preparing >= 0) vf_cancel_preparing(&queue, (unsigned)preparing);
    vf_stop(&queue);
    vf_destroy(&queue);
  }
  started = 0;
  preparing = -1;
  detach();
}
/* Hold input sampling until just before the frame is needed: lower touch lag. */
static int reserve(void) {
  unsigned slot;
  if (start() || vf_acquire(&queue, &slot)) return -1;
  VFVsync v;
  if (vsync(&v)) { vf_cancel_preparing(&queue, slot); errno = EIO; return -1; }
  pthread_mutex_lock(&queue.lock);
  VFPhase p = phase;
  int waiting = 0;
  VFSlot *other = &queue.slots[slot ^ 1];
  if (other->state == VF_PENDING || (other->state == VF_WORKING && committed < other->timing.sequence)) waiting = 1;
  VFToken token = {&queue, queue.slots[slot].timing.generation, queue.slots[slot].timing.sequence};
  pthread_mutex_unlock(&queue.lock);
  if (vf_wait_until(&token, vf_input_deadline(&p, &v, vg_now(), (uint64_t)latency_us, waiting))) {
    pthread_mutex_lock(&queue.lock);
    int e = queue.error;
    pthread_mutex_unlock(&queue.lock);
    vf_cancel_preparing(&queue, slot);
    errno = e ? e : EIO;
    return -1;
  }
  preparing = (int)slot;
  return 0;
}
int vg_phone_seal(void) { return vf_seal(&queue, (unsigned)preparing); }

/* ---- Frame report: real presentation times, with every missed refresh counted ---- */
#ifndef VG_REPORT_FRAMES
#define VG_REPORT_FRAMES 600
#endif
static uint32_t interval[VG_REPORT_FRAMES], cpu[VG_REPORT_FRAMES], gpu_wait[VG_REPORT_FRAMES], sent_us[VG_REPORT_FRAMES];
static unsigned samples;
static uint64_t last_present;
static int by_value(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return (x > y) - (x < y);
}
static void collect(void) {
  VioletFrameTiming t[8];
  uint64_t lost;
  size_t n = vf_timings(&queue, t, 8, &lost);
  for (size_t i = 0; i < n; i++) {
    if (t[i].outcome != VIOLET_FRAME_PRESENTED) { last_present = 0; continue; }
    if (last_present) {
      interval[samples] = (uint32_t)(t[i].present_end - last_present);
      cpu[samples] = (uint32_t)(t[i].seal_end - t[i].record_begin);
      gpu_wait[samples] = (uint32_t)t[i].service_us;
      sent_us[samples] = (uint32_t)t[i].upload_us;
      samples++;
    }
    last_present = t[i].present_end;
    if (samples < VG_REPORT_FRAMES) continue;
    uint64_t total = 0;
    unsigned late = 0;
    for (unsigned k = 0; k < samples; k++) { total += interval[k]; late += interval[k] > 25000; }
    uint32_t *lists[] = {interval, cpu, gpu_wait, sent_us};
    for (unsigned k = 0; k < 4; k++) qsort(lists[k], samples, sizeof(uint32_t), by_value);
    unsigned p95 = samples * 95 / 100, p99 = samples * 99 / 100, mid = samples / 2;
    fprintf(stderr, "vg frames=%u fps=%u.%02u present_us p50=%u p95=%u p99=%u max=%u missed=%u cpu_us p50=%u p95=%u upload_us p50=%u p95=%u gpu_us p50=%u p95=%u lost=%u\n",
            samples, (unsigned)(samples * 1000000ull / total), (unsigned)(samples * 100000000ull / total % 100),
            interval[mid], interval[p95], interval[p99], interval[samples - 1], late, cpu[mid], cpu[p95], sent_us[mid], sent_us[p95], gpu_wait[mid], gpu_wait[p95], (unsigned)lost);
    samples = 0;
  }
}

/* ---- Where the GPU's time goes ---- */
#ifdef VG_PROBE
/* Build with -D VG_PROBE=N: the game stops at frame N, then every draw is timed
 * alone and left out. What no draw accounts for (compute, clears, the copy out)
 * shows as "none". Returns 1 when done, 0 while the game still runs. */
static int probe(void) {
  enum { TURNS = 24, SKIP = 4 }; /* the queue holds two frames of the step before */
  static VgDraw held[VG_DRAWS];
  static uint32_t took[TURNS], none;
  static int frame, step = -1, turn;
  VgDraw *d = (VgDraw *)vg_range(VG_DRAW);
  if (step < 0) {
    if (frame++ < VG_PROBE) return 0;
    memcpy(held, d, sizeof held);
    VioletFrameTiming old[8];
    uint64_t lost;
    while (vf_timings(&queue, old, 8, &lost)) {}
    step = 0;
  }
  if (turn == TURNS) {
    VioletFrameTiming t[8];
    uint64_t lost;
    unsigned got = 0;
    size_t n;
    for (unsigned waited = 0; got < TURNS && waited < 1000; waited++) { /* this frame's slot is taken, so the queue never empties */
      n = vf_timings(&queue, t, 8, &lost);
      for (size_t i = 0; i < n; i++) if (got < TURNS) took[got++] = (uint32_t)t[i].service_us;
      if (!n) nanosleep(&(struct timespec){0, 1000000}, NULL);
    }
    if (got < TURNS) { fprintf(stderr, "vg probe: frames missing\n"); return 1; }
    qsort(took + SKIP, TURNS - SKIP, sizeof *took, by_value);
    uint32_t mid = took[SKIP + (TURNS - SKIP) / 2];
    if (step == 1) none = mid;
    if (step < 2) fprintf(stderr, "vg probe %s: %u us\n", step ? "none" : "all", mid);
    else fprintf(stderr, "vg probe draw %d %s: %u us (%d over none), %u indices x %u\n", (step - 2) / 2, step & 1 ? "left out" : "alone", mid, (int)mid - (int)none,
                 held[(step - 2) / 2].count, held[(step - 2) / 2].instances);
    turn = 0;
    do step++; while (step >= 2 && step < 2 + 2 * VG_DRAWS && (!held[(step - 2) / 2].instances || held[(step - 2) / 2].count <= 3));
  }
  if (step >= 2 + 2 * VG_DRAWS) return 1;
  turn++;
  for (int i = 0; i < VG_DRAWS; i++) {
    int on = step == 0 || (step >= 2 && (step & 1) == (i != (step - 2) / 2));
    d[i] = on ? held[i] : (VgDraw){0};
  }
  vg_dirty(VG_DRAW, 0, sizeof held);
  return -1;
}
#endif

/* ---- Lifecycle ---- */
static int next_event(int fd, VgEvent *e, int block) {
  struct pollfd p = {fd, POLLIN, 0};
  int n;
  do n = poll(&p, 1, block ? -1 : 0); while (n < 0 && errno == EINTR);
  if (!n) return 0;
  if (n < 0 || !(p.revents & POLLIN)) return -1;
  ssize_t bytes;
  do bytes = read(fd, e, sizeof *e); while (bytes < 0 && errno == EINTR);
  return bytes == sizeof *e ? 1 : -1;
}
static int play(int events) {
  int focused = 1, failed = 0, gone = 0, retried = 0;
  for (;;) {
    int invalidated = 0, was = focused;
    if (focused && !failed && reserve()) { failed = 1; gone = errno == ENODEV; }
    for (int i = 0; i < 64; i++) {
      VgEvent e;
      int n = next_event(events, &e, !focused && !i);
      if (!n) break;
      if (n < 0) return 2;
      if (e.type == VG_LIFECYCLE) {
        if (e.value == VG_EXIT) return 0;
        if (e.value == VG_FOCUS && !focused) { focused = 1; vg_app_focus(1); }
        if (e.value == VG_BLUR || e.value == VG_LOW_MEMORY) {
          if (e.value == VG_BLUR && focused) { focused = 0; vg_app_focus(0); }
          stop();
          invalidated = 1;
          last_present = 0;
        }
      } else if (focused) {
        e.y -= VG_BAR;
        vg_app_event(&e);
      }
    }
    /* The system takes the GPU before it reports lost focus, so a draw can fail
     * first. Only a lifecycle event or one lost device may be retried. */
    if (invalidated) { failed = gone = retried = 0; continue; }
    if (failed) {
      if (!gone || retried) { fprintf(stderr, "vg: stopped, errno %d %s\n", errno, vg_problem()); return 3; }
      stop();
      failed = gone = 0;
      retried = 1;
      continue;
    }
    if (!was || !focused) continue;
    uint64_t begin = vg_now();
#ifdef VG_PROBE
    int held = probe();
    int leave = held < 0 ? 0 : held ? 1 : vg_app_frame(begin);
#else
    int leave = vg_app_frame(begin);
#endif
    if (leave) return 0;
    if (vg_seal()) { failed = 1; gone = errno == ENODEV; preparing = -1; continue; }
    unsigned slot = (unsigned)preparing;
    preparing = -1;
    if (vf_schedule(&queue, slot, VG_SCREEN_Y)) { failed = 1; gone = errno == ENODEV; continue; }
    uint64_t took = vg_now() - begin;
    latency_us = (int)((7 * (uint64_t)latency_us + (took > 100000 ? 100000 : took)) / 8);
#ifndef VG_PROBE
    collect();
#endif
    if (retried && !vf_drain(&queue)) retried = 0;
  }
}

/* A picture's first way to the GPU leads through memory never used before, three
 * times: each 4 KB of it is a system call. An app may have some thread touch it all,
 * 256 KB at a time, while the frames go on: adding nothing keeps what they write. */
int vg_touch(void) {
  static unsigned r, copy;
  static uint32_t at;
  if (r == VG_RANGES) return 0;
  uint8_t *p = copy ? packets[copy - 1].data[r] : vg_maps[r];
  for (int i = 0; i < 64 && at < vg_range_bytes(r); i++, at += 4096) __atomic_fetch_add(p + at, 0, __ATOMIC_RELAXED);
  if (at >= vg_range_bytes(r)) { at = 0; if (++copy == 3) { copy = 0; r++; } }
  return 1;
}
int vg_open(void) {
  for (unsigned r = 0; r < VG_RANGES; r++) {
    vg_maps[r] = calloc(1, vg_range_bytes(r));
    packets[0].data[r] = calloc(1, vg_range_bytes(r));
    packets[1].data[r] = calloc(1, vg_range_bytes(r));
    if (!vg_maps[r] || !packets[0].data[r] || !packets[1].data[r]) return -1;
  }
  for (unsigned i = 0; i < vg_region_count && i < sizeof vg_recorded_pitch / 4; i++) vg_pitch[i] = vg_recorded_pitch[i];
  return 0;
}
#ifndef VG_PHONE_TEST
int main(void) {
  vg_heap_warm((size_t)VG_WARM_MB << 20);
  uint32_t info[6];
  int events = open("/dev/violet/events", O_RDONLY);
  screen = open("/dev/violet/screen", O_RDWR);
  if (screen < 0 || events < 0 || ioctl(screen, 0x5601, info) || info[0] != VG_W || info[1] != VG_H + VG_SCREEN_Y) return 1;
  if (vg_open() || vg_app_open()) return 6;
  int result = play(events);
  stop();
  vg_app_close();
  return result;
}
#endif
