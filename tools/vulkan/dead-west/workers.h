/* A thread that draws the engine's pictures while the script runs; the script's
 * thread draws too whenever it has to wait. The phone gives an app two more fast
 * cores: this thread keeps one, frames and sound share the other (app.c).
 *
 * Each thread owns a whole copy of the engine. Calls that change the game are
 * noted and repeated, in order, in every copy, so any copy draws the picture
 * the script's own engine would have drawn. If no thread can be started, the
 * script's engine draws each picture as soon as it is asked for. */
#pragma once
#include <stdint.h>
#include <string.h>
enum { WORKERS = 1, JOB_AFTER = 4 };
typedef struct Job {
  void (*run)(struct Job *, uint8_t *memory); /* memory: an engine that is up to date */
  struct Job *after[JOB_AFTER];               /* started earlier, and finished first */
  int waits;
  enum { JOB_DONE, JOB_WAITING, JOB_RUNNING } state;
} Job;
void job_start(Job *);
void job_wait(const Job *);
void jobs_wait(void); /* for all of them */
/* While there is no picture to draw, the worker makes what ahead.c lists. That
 * calls this often: on the worker, pictures wanted meanwhile are drawn first. */
void worker_breath(void);
void worker_pause(void); /* in a loop that waits for memory to change */

/* Numbers go to the engine as 32 bits, floats by their bits. */
static inline uint32_t bits_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float real_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
enum { ENGINE_ARGS = 9 };
void engine_open(uint8_t *memory); /* the script has a new engine: make new copies */
void worker_nudge(void); /* there may be something to make ahead */
uint8_t *engine_own(void); /* the script's engine */
void engine_note(int call, const uint32_t *args, int n); /* the script's engine is about to change */

/* A picture call answers with a place in the engine's stack, far below what the
 * stack uses, where nothing is drawn: canvas.c finds there what to draw. */
typedef struct { int call, w, h; uint32_t arg[ENGINE_ARGS]; } Picture;
uint32_t engine_picture(int call, const uint32_t *args, int n);
const Picture *engine_wanted(const uint8_t *place); /* NULL: ordinary bytes */
