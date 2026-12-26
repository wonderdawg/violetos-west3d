/* The real phone client against a fake kernel. Checks that the bytes the GPU
 * would read always equal the frame the game sealed, across queueing, focus
 * loss and one lost device, and that a second loss stops the app. */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
static int fake_ioctl(int fd, unsigned long request, ...);
static int fake_open(const char *path, int flags, ...);
static int fake_close(int fd);
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#define ioctl fake_ioctl
#define open fake_open
#define close fake_close
#define VG_PHONE_TEST
#define VG_REPORT_FRAMES 60
#include "../vg_phone.c"
#undef ioctl
#undef open
#undef close
#include <assert.h>
#include <stdatomic.h>
/* The assembler stub's symbols are char arrays; a tiny program stands in. */
__asm__(".data\n.globl _vg_program\n.globl _vg_program_end\n_vg_program:\n.space 256\n_vg_program_end:\n.text\n");
const VgRegion vg_regions[] = {{"free", VG_STORAGE, 0, VG_ARENA, 0, 0, 0}};
const unsigned vg_region_count = 1;

static uint8_t *device[VG_RANGES];
static atomic_int live, submits, presents, fail_at = -1, fail_code, bad;
static atomic_uint handles;
static uint32_t expected[4096]; /* checksum of each sealed frame, by frame number */
static unsigned frames, stop_after;
static int mode, script_at;

static uint32_t sum(uint8_t *const *m) {
  uint32_t h = 2166136261u;
  for (unsigned r = 0; r < VG_RANGES; r++) {
    const uint32_t *w = (const uint32_t *)m[r];
    for (uint32_t i = 0; i < vg_range_bytes(r) / 4; i += r == VG_ARENA_RANGE ? 257 : 1) h = (h ^ w[i]) * 16777619u;
  }
  return h;
}
static int fake_open(const char *path, int flags, ...) { (void)path; (void)flags; return 100; }
static int fake_close(int fd) { (void)fd; return 0; }
static int fake_ioctl(int fd, unsigned long request, ...) {
  va_list a; va_start(a, request); void *p = va_arg(a, void *); va_end(a); (void)fd;
  if (request == 0x5605) { VFVsync *v = p; uint64_t now = vg_now(); v->period_us = 2000; v->start_us = now - now % 2000; v->sequence = (uint32_t)(now / 2000);
    static _Thread_local int asked;
    if (mode == 0 && ++asked == 40) usleep(20000); /* each thread is once held up for ten refreshes: a late frame, not an error */
    return 0;
  }
  if (request == VIOLET_GPU_IOC_CREATE_TARGET) {
    if (live) { errno = ENOMEM; return -1; }
    live = 1; ((struct violet_gpu_create_target *)p)->handle_out = ++handles;
    for (unsigned r = 0; r < VG_RANGES; r++) memset(device[r], 0xa5, vg_range_bytes(r)); /* never assume zeroed memory */
    return 0;
  }
  if (request == VIOLET_GPU_IOC_DESTROY) { assert(live); live = 0; return 0; }
  if (request == 0xc010568bUL) return 0;
  if (request == VIOLET_GPU_IOC_GET_CAPS) { memset(p, 0, sizeof(struct violet_gpu_caps)); return 0; }
  if (request == 0xc018568cUL) {
    struct { uint32_t t, address, bytes, z; uint64_t source; } *u = p;
    assert(live && u->t == handles);
    if (!u->address) return 0;
    for (unsigned r = 0; r < VG_RANGES; r++)
      if (u->address >= vg_recorded_ranges[r] && u->address - vg_recorded_ranges[r] < vg_range_bytes(r)) {
        uint32_t at = u->address - vg_recorded_ranges[r];
        assert(at + u->bytes <= vg_range_bytes(r));
        if (r == VG_VERTEX) assert(!(at % 32) && !(u->bytes % 32));
        if (r == VG_INSTANCE) assert(!(at % 128) && !(u->bytes % 128));
        if (r == VG_UNIFORM || r == VG_DRAW) assert(!at && u->bytes == vg_range_bytes(r));
        memcpy(device[r] + at, (void *)(uintptr_t)u->source, u->bytes);
        return 0;
      }
    assert(!"address outside the signed ranges");
  }
  if (request == 0xc050568aUL) {
    struct { uint32_t t, pipeline, push[16], fence, sample; } *s = p;
    if (submits == fail_at || (mode == 3 && submits > fail_at)) { submits++; errno = fail_code; return -1; }
    submits++;
    for (unsigned i = 0; i < VG_DRAWS; i++) assert(((VgDraw *)device[VG_DRAW])[i].count);
    uint32_t n = *(uint32_t *)device[VG_ARENA_RANGE];
    if (n >= 4096 || sum(device) != expected[n]) { fprintf(stderr, "frame %u reached the GPU with wrong bytes\n", n); bad++; }
    s->fence = (uint32_t)submits;
    return 0;
  }
  if (request == VIOLET_GPU_IOC_PRESENT) {
    static atomic_int busy;
    struct violet_gpu_present *q = p;
    assert(q->y == VG_SCREEN_Y && q->h == VG_H && q->y + q->h == 1600);
    if (++busy % 7 == 0) { errno = EAGAIN; return -1; }
    presents++;
    return 0;
  }
  assert(!"unexpected request");
}

static int event_pipe[2];
static void tell(int value) { VgEvent e = {0, VG_LIFECYCLE, 0, 0, 0, value}; assert(write(event_pipe[1], &e, sizeof e) == sizeof e); }
static int focus_calls;
int vg_app_open(void) { return 0; }
void vg_app_event(const VgEvent *e) { (void)e; }
void vg_app_focus(int f) { (void)f; focus_calls++; }
void vg_app_close(void) {}
int vg_app_frame(uint64_t now) {
  (void)now;
  if (frames == stop_after) return 1;
  uint32_t n = frames++, x = n * 2654435761u;
  uint32_t *arena = vg_range(VG_ARENA_RANGE);
  arena[0] = n;
  vg_dirty(VG_ARENA_RANGE, 0, 4);
  /* Scattered writes at a rate that overlaps between the two slots. */
  for (int i = 0; i < 90; i++) {
    x = x * 1664525u + 1013904223u;
    uint32_t at = (x >> 8) % (VG_ARENA / 4 / 257 - 1) * 257;
    if (!at) continue;
    arena[at] = x;
    vg_dirty(VG_ARENA_RANGE, at * 4, 4);
  }
  uint32_t v = x % VG_VERTICES;
  ((VgVertex *)vg_range(VG_VERTEX))[v].u = (float)n;
  vg_dirty(VG_VERTEX, v * 32 + 16, 4);
  ((float *)vg_range(VG_INSTANCE))[(x % VG_INSTANCES) * 32 + 5] = (float)n;
  vg_dirty(VG_INSTANCE, (x % VG_INSTANCES) * 128 + 20, 4);
  vg_set_draw(n % VG_DRAWS, 0, 3 * (n % 9), 0, 1);
  /* What must arrive: this frame, with one zero-area triangle in every empty draw. */
  VgDraw set[VG_DRAWS], *draws = vg_range(VG_DRAW);
  memcpy(set, draws, sizeof set);
  for (unsigned i = 0; i < VG_DRAWS; i++) if (!draws[i].count) draws[i] = (VgDraw){3, 1, VG_INDICES - 3, 0, 0};
  expected[n] = sum(vg_maps);
  memcpy(draws, set, sizeof set);
  if (mode == 1 && n == 40) { tell(VG_BLUR); tell(VG_FOCUS); }
  if (mode == 1 && n == 60) tell(VG_LOW_MEMORY);
  return 0;
}
int main(void) {
  for (unsigned r = 0; r < VG_RANGES; r++) device[r] = malloc(vg_range_bytes(r));
  assert(!vg_open());
  for (mode = 0; mode < 5; mode++) {
    assert(!pipe(event_pipe));
    frames = 0; submits = presents = 0; fail_at = -1; focus_calls = 0; stop_after = 100; last_present = 0; samples = 0;
    if (mode == 2) { fail_at = 30; fail_code = ENODEV; }  /* one lost device: recover */
    if (mode == 3) { fail_at = 30; fail_code = ENODEV; }  /* stays lost: stop, do not spin */
    if (mode == 4) { fail_at = 30; fail_code = EINVAL; }  /* a refused frame is an error, never retried */
    int result = play(event_pipe[0]);
    stop();
    assert(!live && !bad);
    if (mode < 3) assert(result == 0 && frames == 100 && presents >= 90);
    else assert(result == 3 && submits < 40);
    if (mode == 1) assert(focus_calls == 2 && handles >= 3);
    close(event_pipe[0]); close(event_pipe[1]);
  }
  puts("phone client: pass");
  return 0;
}
