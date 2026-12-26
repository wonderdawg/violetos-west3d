#include "workers.h"
#include "ahead.h"
#include "canvas.h"
#include "west.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include "west_run.h" /* west_run(): any call by its number */

enum { MOST = 512, NOTES = 1024, PAGES = 1024, TOKENS = 64 };
typedef struct { int call; uint32_t arg[ENGINE_ARGS]; } Note;
typedef struct { pthread_t thread; uint8_t *memory; uint32_t knows; } Worker;
static Worker worker[WORKERS];
static int running; /* threads; only the script's thread starts and stops them */
static uint8_t *own; /* the script's engine */
static int touched; /* bytes of the two engines, see touch() */
/* On the phone a system call waits behind the GPU, whose service answers a draw
 * only when it is finished: waking a thread could take 20 ms. So work changes
 * hands through memory alone. `lock` guards everything here, and Job.state and
 * Worker.knows, for a few instructions at a time; `bell` moves with each
 * change. Only a thread without work for IDLE_US sleeps in the system. Notes
 * below `noted` stay as they are until every worker knows them. */
enum { IDLE_US = 3000000 }; /* longer than the game's own pauses between two pages */
static atomic_uint bell;
static atomic_flag held = ATOMIC_FLAG_INIT;
static pthread_mutex_t bed = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t morning = PTHREAD_COND_INITIALIZER;
static atomic_int asleep; /* 1: a worker waits in bed, or is about to look at the bell and then wait */
static Job *queue[MOST];
static int queued, first, left, leaving;
static Note notes[NOTES];
static uint32_t noted;
static atomic_uintptr_t drawer; /* the worker's thread */

static void breathe(void) {
#ifdef __aarch64__
  __asm__ volatile("isb");
#else
  sched_yield();
#endif
}
static void hold(void) { while (atomic_flag_test_and_set_explicit(&held, memory_order_acquire)) breathe(); }
static void let_go(void) { atomic_flag_clear_explicit(&held, memory_order_release); }
/* With the lock: lets the others in until something has changed. */
static void listen(void) {
  unsigned was = atomic_load(&bell);
  let_go();
  while (atomic_load(&bell) == was) breathe();
  hold();
}
static void ring(void) { atomic_fetch_add(&bell, 1); }
/* After ring(), without the lock. One call is enough: a sleeper takes a while to
 * rise, and calling it again for every job until then held one frame for 72 ms. */
static void wake(void) {
  if (!atomic_load(&asleep) || !atomic_exchange(&asleep, 0)) return;
  pthread_mutex_lock(&bed);
  pthread_cond_broadcast(&morning);
  pthread_mutex_unlock(&bed);
}
static uint64_t clock_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
/* A worker without work, with the lock. */
static void idle(void) {
  if (leaving) return; /* its bell rang while this worker was busy, and will not ring again */
  unsigned was = atomic_load(&bell);
  let_go();
  uint64_t since = clock_us();
  for (unsigned i = 1; atomic_load(&bell) == was; i++) {
    breathe();
    if (i % 256 || clock_us() - since < IDLE_US) continue;
    pthread_mutex_lock(&bed);
    for (atomic_store(&asleep, 1); atomic_load(&bell) == was; atomic_store(&asleep, 1)) pthread_cond_wait(&morning, &bed);
    atomic_store(&asleep, 0);
    pthread_mutex_unlock(&bed);
  }
  hold();
}

static int ready(const Job *j) {
  for (int i = 0; i < j->waits; i++) if (j->after[i]->state != JOB_DONE) return 0;
  return j->state == JOB_WAITING;
}
static Job *next_job(void) {
  while (first < queued && queue[first]->state != JOB_WAITING) first++;
  for (int i = first; i < queued; i++) if (ready(queue[i])) return queue[i];
  return NULL;
}
/* With the lock. A finished job leaves the queue at once: its paper may be freed next. */
static void finished(Job *j) {
  int at = 0;
  while (queue[at] != j) at++;
  queued--;
  if (at < first) first--;
  memmove(queue + at, queue + at + 1, (size_t)(queued - at) * sizeof *queue);
  j->state = JOB_DONE;
  left--;
}
/* With the lock: a job, or news of the game; 0 if there is neither. */
static int turn(Worker *w) {
  Job *j = next_job();
  if (!j && w->knows == noted) return 0;
  if (j) j->state = JOB_RUNNING;
  uint32_t from = w->knows, upto = noted;
  let_go();
  for (uint32_t i = from; i != upto; i++) west_run(w->memory, notes[i % NOTES].call, notes[i % NOTES].arg);
  if (j) j->run(j, w->memory);
  hold();
  w->knows = upto;
  if (j) finished(j);
  ring();
  return 1;
}
/* The first touch of each 4 KB of new memory costs the phone a system call, and
 * an engine's first large figure needs thousands: a new ride's first frame took
 * 70 ms. So both engines are touched through once, a little at a time, while the
 * title shows. Adding nothing keeps what the script's thread writes meanwhile. */
static int touch(uint8_t *const memory[2]) {
  enum { ENOUGH = 17 << 20, SLICE = 1 << 18, PAGE = 4096 };
  if (touched == 2 * ENOUGH) return 0;
  uint8_t *p = memory[touched / ENOUGH] + touched % ENOUGH;
  for (int i = 0; i < SLICE; i += PAGE) __atomic_fetch_add(p + i, 0, __ATOMIC_RELAXED);
  touched += SLICE;
  return 1;
}
/* A new ride makes some thirty pictures, of up to 384 x 384, before the last ride's
 * are given back: 14 MB more than was in use before. */
static int stock(void) {
#ifdef VIOLET_MESH_PHONE
  extern int vg_heap_stock(size_t, int), vg_heap_ready(void), vg_touch(void); /* game-kit/vg_heap.h, vg.h */
  if (vg_touch()) return 1;
  static int stocked;
  if (stocked < 52) { stocked += 2; if (!vg_heap_stock(384 * 384 * 4, 2)) return 1; }
  if (stocked == 52) { stocked++; vg_heap_stock(2408 << 10, 2); return 1; } /* a large mark on the ground, in a fight */
  return vg_heap_ready(); /* everything else: the dead, words, sounds */
#endif
  return 0;
}
/* Whether stock() has something to do again. */
static int low(void) {
#ifdef VIOLET_MESH_PHONE
  extern int vg_heap_low(void);
  return vg_heap_low();
#else
  return 0;
#endif
}
static void *work(void *arg) {
  Worker *w = arg;
  int spare = 1;
  uint64_t topped = 0;
  atomic_store(&drawer, (uintptr_t)pthread_self());
  hold();
  while (!leaving) {
    if (turn(w)) continue;
    let_go();
    const int more = canvas_ahead(w->memory);
    hold();
    if (more) continue;
    if (turn(w)) continue; /* before idle() reads the bell */
    if (!spare) {
      let_go();
      const int made = canvas_first(w->memory);
      hold();
      if (made) continue;
      if (turn(w)) continue;
      /* All was made once. New memory again, but a little for each frame: with system
       * calls one after another here, the finished frames were handed over late. */
      uint64_t now = clock_us();
      if (now - topped < 16000 || !low()) { idle(); continue; }
      topped = now;
      let_go();
      stock();
      hold();
      continue;
    }
    let_go();
    spare = ahead_some() || canvas_first(w->memory) || touch((uint8_t *const[2]){own, w->memory}) || stock();
    hold(); /* and look again: work may have come meanwhile */
  }
  let_go();
  return NULL;
}
void worker_breath(void) {
  static unsigned seen;
  if ((uintptr_t)pthread_self() != atomic_load_explicit(&drawer, memory_order_relaxed)) return;
  unsigned now = atomic_load(&bell);
  if (now == seen) return;
  seen = now;
  hold();
  while (turn(&worker[0])) {}
  let_go();
}
void worker_pause(void) { breathe(); }
/* With the lock: the script's thread draws too while it has to wait. Its engine
 * is as the jobs need it, for engine_note() lets none outlive a change. */
static void help(void) {
  Job *j = next_job();
  if (!j) { listen(); return; }
  j->state = JOB_RUNNING;
  let_go();
  j->run(j, own);
  hold();
  finished(j);
  ring();
}

void job_start(Job *j) {
  if (!running) { j->run(j, own); return; }
  hold();
  while (queued == MOST) help();
  j->state = JOB_WAITING;
  queue[queued++] = j;
  left++;
  ring();
  let_go();
  wake();
}
void job_wait(const Job *j) {
  hold();
  while (j->state != JOB_DONE) help();
  let_go();
}
void jobs_wait(void) {
  hold();
  while (left) help();
  let_go();
}

/* ---- The engine ---- */
static void leave(void) {
  jobs_wait();
  hold();
  leaving = 1;
  ring();
  let_go();
  wake();
  while (running) pthread_join(worker[--running].thread, NULL);
}
void engine_open(uint8_t *memory) {
  enum { BYTES = (PAGES << 16) + 65536 }; /* as in host.c: only pages that are touched take memory */
  static int once;
  if (!once++) atexit(leave);
  leave();
  own = memory;
  touched = 0;
  leaving = 0;
  noted = 0;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 1 << 20); /* musl's own choice is 128 KB */
  for (int i = 0; i < WORKERS; i++) {
    Worker *w = &worker[i];
    if (w->memory) munmap(w->memory - 65536, BYTES);
    uint8_t *p = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    *w = (Worker){.memory = p == MAP_FAILED ? NULL : p + 65536};
    if (!w->memory) break;
    west_start(w->memory, PAGES);
    if (pthread_create(&w->thread, &a, work, w)) break;
    running++;
  }
  pthread_attr_destroy(&a);
  if (running < WORKERS) fprintf(stderr, "west: %d of %d drawing threads\n", running, WORKERS);
}
uint8_t *engine_own(void) { return own; }
void worker_nudge(void) { ring(); }
void engine_note(int call, const uint32_t *args, int n) {
  if (!running) return;
  hold();
  while (left) help(); /* those pictures show the game as it is now */
  for (int i = 0; i < running; i++) while (noted - worker[i].knows == NOTES) listen();
  Note *k = &notes[noted++ % NOTES];
  k->call = call;
  memcpy(k->arg, args, (size_t)n * 4);
  ring();
  let_go();
  wake();
}

static Picture wanted[TOKENS];
uint32_t engine_picture(int call, const uint32_t *args, int n) {
  static unsigned next;
  unsigned i = next++ % TOKENS;
  Picture *p = &wanted[i];
  *p = (Picture){.call = call};
  memcpy(p->arg, args, (size_t)n * 4);
  if (call == CALL_FRAME) { /* figures.js: the hunter, the rider, everyone else */
    p->w = args[0] == -2u ? 664 : args[0] == -1u ? 432 : 272;
    p->h = args[0] == -2u ? 928 : args[0] == -1u ? 404 : 288;
  } else if (call == CALL_CORN) { p->w = 392; p->h = 208; }
  else if (call == CALL_MAST) { p->w = 208; p->h = 448; }
  else if (call == CALL_DIRT_TILE) p->w = p->h = 384;
  else { p->w = (int)args[2]; p->h = (int)args[3]; } /* the light */
  return 64 * (i + 1);
}
const Picture *engine_wanted(const uint8_t *place) {
  uintptr_t at = (uintptr_t)place - (uintptr_t)own;
  return own && at && at <= 64 * TOKENS && at % 64 == 0 ? &wanted[at / 64 - 1] : NULL;
}
