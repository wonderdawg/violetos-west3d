#include "vg_heap.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

/* Sizes go in steps of 16 bytes up to 512, then in four steps to each doubling. */
enum { NEXT = 1 << 25, LOW = 1 << 23, SLICE = 1 << 14, PAGE = 4096 };
enum { STEP = 16, SMALL = 512, FINE = SMALL / STEP, CLASSES = FINE + 1 + 4 * 32, REGION = 1 << 22 };
typedef union Head {
  struct { uint32_t kind, back; } s; /* back: from this head to the block's own */
  char room[16];
} Head;
typedef struct Free { struct Free *next; } Free;
static Free *spare[CLASSES];
static char *at, *end; /* fresh memory: all zero */
static size_t taken;
static char *next; /* a region whose pages have all been touched, for when this one is full */
static int refused; /* the system has no more */
static char *seen; /* the end of the region that vg_heap_ready() went through last */
static atomic_flag held = ATOMIC_FLAG_INIT;

static void hold(void) {
  while (atomic_flag_test_and_set_explicit(&held, memory_order_acquire)) {
#ifdef __aarch64__
    __asm__ volatile("isb");
#endif
  }
}
static void let_go(void) { atomic_flag_clear_explicit(&held, memory_order_release); }

static unsigned kind_of(size_t n) {
  if (n <= SMALL) return (unsigned)((n + STEP - 1) / STEP);
  unsigned top = 63 - (unsigned)__builtin_clzll(n - 1); /* 2^top < n <= 2^(top+1) */
  return FINE + 1 + (top - 9) * 4 + (unsigned)((n - 1 - ((size_t)1 << top)) >> (top - 2));
}
static size_t bytes_of(unsigned kind) {
  if (kind <= FINE) return (size_t)kind * STEP;
  unsigned k = kind - FINE - 1, top = 9 + k / 4;
  return ((size_t)1 << top) + ((size_t)(k % 4 + 1) << (top - 2));
}
/* With the lock. */
static int grow(size_t need) {
  size_t bytes = need > REGION ? (need + 65535) & ~(size_t)65535 : REGION;
  char *p = next;
  if (p && need <= NEXT) { bytes = NEXT; next = NULL; seen = p + bytes; }
  else {
    p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return -1;
    taken += bytes;
  }
  if (p == end) { end += bytes; return 0; }
  /* What is left of the old region goes to the lists. */
  while (end - at >= (ptrdiff_t)(sizeof(Head) + STEP)) {
    size_t left = (size_t)(end - at) - sizeof(Head);
    unsigned k = kind_of(left);
    while (bytes_of(k) > left) k--;
    Head *h = (Head *)at;
    h->s.kind = k;
    Free *f = (Free *)(h + 1);
    f->next = spare[k]; spare[k] = f;
    at += sizeof(Head) + bytes_of(k);
  }
  at = p; end = p + bytes;
  return 0;
}
static void *take(size_t n, int *fresh) {
  if (n > (size_t)1 << 31) { errno = ENOMEM; return NULL; }
  unsigned kind = kind_of(n ? n : 1);
  hold();
  /* A large block may stand in for one up to a doubling smaller. */
  for (unsigned k = kind, most = kind > FINE + 28 ? kind + 3 : kind; k <= most && k < CLASSES; k++) {
    Free *f = spare[k];
    if (!f) continue;
    spare[k] = f->next;
    let_go();
    *fresh = 0;
    return f;
  }
  size_t need = sizeof(Head) + bytes_of(kind);
  if ((size_t)(end - at) < need && grow(need)) { let_go(); errno = ENOMEM; return NULL; }
  Head *h = (Head *)at;
  at += need;
  let_go();
  h->s.kind = kind;
  *fresh = 1;
  return h + 1;
}

void *malloc(size_t n) { int fresh; return take(n, &fresh); }
void *calloc(size_t a, size_t b) {
  size_t n;
  int fresh;
  if (__builtin_mul_overflow(a, b, &n)) { errno = ENOMEM; return NULL; }
  void *p = take(n, &fresh);
  return p && !fresh ? memset(p, 0, n) : p;
}
static Head *head_of(void *p) {
  Head *h = (Head *)p - 1;
  return (Head *)((char *)h - h->s.back);
}
void free(void *p) {
  if (!p) return;
  Head *h = head_of(p);
  Free *f = (Free *)(h + 1);
  hold();
  f->next = spare[h->s.kind]; spare[h->s.kind] = f;
  let_go();
}
size_t malloc_usable_size(void *p) {
  if (!p) return 0;
  Head *h = head_of(p);
  return bytes_of(h->s.kind) - (size_t)((char *)p - (char *)(h + 1));
}
void *realloc(void *p, size_t n) {
  if (!p) return malloc(n);
  size_t room = malloc_usable_size(p);
  if (n <= room) return p;
  void *q = malloc(n);
  if (!q) return NULL;
  memcpy(q, p, room);
  free(p);
  return q;
}
void *memalign(size_t align, size_t n) {
  if (align & (align - 1)) { errno = EINVAL; return NULL; }
  if (align <= 16) return malloc(n);
  if (n > SIZE_MAX - align) { errno = ENOMEM; return NULL; }
  char *p = malloc(n + align);
  if (!p) return NULL;
  char *q = (char *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1));
  if (q != p) ((Head *)q - 1)->s.back = (uint32_t)(q - p); /* at least 16 bytes on */
  return q;
}
void *aligned_alloc(size_t align, size_t n) { return memalign(align, n); }
int posix_memalign(void **out, size_t align, size_t n) {
  if (align < sizeof(void *) || align & (align - 1)) return EINVAL;
  int was = errno;
  void *p = memalign(align, n);
  errno = was;
  if (!p) return ENOMEM;
  *out = p;
  return 0;
}

void vg_heap_warm(size_t bytes) {
  hold();
  if ((size_t)(end - at) >= bytes || !grow(bytes)) {
    char *p = (char *)(((uintptr_t)at + 4095) & ~(uintptr_t)4095), *stop = (size_t)(end - at) < bytes ? end : at + bytes;
    for (; p < stop; p += 4096) *(volatile char *)p = 0;
  }
  let_go();
}
int vg_heap_stock(size_t size, int count) {
  const unsigned kind = kind_of(size);
  const size_t each = sizeof(Head) + bytes_of(kind), bytes = (each * (size_t)count + 65535) & ~(size_t)65535;
  char *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return -1;
  for (char *q = p; q < p + bytes; q += 4096) *(volatile char *)q = 0;
  Free *top = NULL, *bottom = NULL;
  for (int i = 0; i < count; i++) {
    Head *h = (Head *)(p + each * (size_t)i);
    h->s.kind = kind;
    Free *f = (Free *)(h + 1);
    f->next = top; top = f;
    if (!bottom) bottom = f;
  }
  if (!bottom) return 0;
  hold();
  bottom->next = spare[kind]; spare[kind] = top;
  taken += bytes;
  let_go();
  return 0;
}
int vg_heap_low(void) {
  hold();
  int low = !refused && (seen != end || (!next && end - at < LOW));
  let_go();
  return low;
}
int vg_heap_ready(void) {
  static char *rest, *made; /* only the one thread that calls this */
  static size_t done;
  int have = 1, old = 1;
  for (int i = 0; i < SLICE / PAGE; i++) {
    hold();
    have = next || (!made && end - at >= LOW);
    old = seen == end;
    if (!old) { /* what is left of the region in use, a page at a time, for the others wait meanwhile */
      if (rest < at || rest > end) rest = at;
      if (rest < end) *(volatile char *)rest = 0;
      rest = (char *)(((uintptr_t)rest & ~(uintptr_t)(PAGE - 1)) + PAGE);
      if (rest >= end) seen = end;
    }
    let_go();
    if (old) break;
  }
  if (!old) return 1;
  if (have) return 0;
  if (!made) {
    made = mmap(NULL, NEXT, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (made == MAP_FAILED) { made = NULL; hold(); refused = 1; let_go(); return 0; }
    done = 0;
  }
  for (int i = 0; i < SLICE; i += PAGE) *(volatile char *)(made + done + i) = 0;
  done += SLICE;
  if (done == NEXT) { hold(); next = made; taken += NEXT; let_go(); made = NULL; }
  return 1;
}
size_t vg_heap_taken(void) { return taken; }
