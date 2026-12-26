#include "heap.h"
#include <stdlib.h>
#include <string.h>
enum { STEP = 16, SMALL = 512, SLAB = 65536 };
/* Every block has its size in front of it, and stays aligned to 16. */
typedef union { size_t size; long double align; char room[16]; } Head;
typedef struct Free { struct Free *next; } Free;
static Free *spare[SMALL / STEP + 1];
static char *slab, *slab_end;

static size_t rounded(size_t n) { return (n + STEP - 1) & ~(size_t)(STEP - 1); }
static size_t size_of(const void *p) { return ((const Head *)p - 1)->size; }
static void *take(size_t n) {
  Head *h;
  if (n > (size_t)1 << 40) return NULL;
  n = rounded(n);
  if (n > SMALL) h = malloc(sizeof *h + n);
  else {
    Free *f = spare[n / STEP];
    if (f) { spare[n / STEP] = f->next; return f; }
    if ((size_t)(slab_end - slab) < sizeof *h + n) { /* the few bytes left over are lost */
      char *more = malloc(SLAB);
      if (!more) return NULL;
      slab = more; slab_end = more + SLAB;
    }
    h = (Head *)slab;
    slab += sizeof *h + n;
  }
  if (!h) return NULL;
  h->size = n;
  return h + 1;
}
static void give(void *p) {
  size_t n = size_of(p);
  if (n > SMALL) { free((Head *)p - 1); return; }
  ((Free *)p)->next = spare[n / STEP];
  spare[n / STEP] = p;
}

static void *script_malloc(JSMallocState *s, size_t n) {
  void *p = s->malloc_size + n > s->malloc_limit ? NULL : take(n);
  if (!p) return NULL;
  s->malloc_count++;
  s->malloc_size += size_of(p) + sizeof(Head);
  return p;
}
static void script_free(JSMallocState *s, void *p) {
  if (!p) return;
  s->malloc_count--;
  s->malloc_size -= size_of(p) + sizeof(Head);
  give(p);
}
static void *script_realloc(JSMallocState *s, void *p, size_t n) {
  if (!p) return n ? script_malloc(s, n) : NULL;
  if (!n) { script_free(s, p); return NULL; }
  size_t old = size_of(p), size = rounded(n);
  if (size == old) return p;
  if (s->malloc_size + n - old > s->malloc_limit || size < n) return NULL;
  void *q;
  if (old > SMALL && size > SMALL) {
    Head *h = realloc((Head *)p - 1, sizeof *h + size);
    if (!h) return NULL;
    h->size = size;
    q = h + 1;
  } else {
    if (!(q = take(n))) return NULL;
    memcpy(q, p, old < size ? old : size);
    give(p);
  }
  s->malloc_size += size - old;
  return q;
}
const JSMallocFunctions script_heap = {script_malloc, script_free, script_realloc, size_of};
