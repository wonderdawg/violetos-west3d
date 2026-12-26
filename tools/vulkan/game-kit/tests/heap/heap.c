/* The phone's allocator under other names, beside this computer's own. */
#include <stdlib.h>
#define malloc h_malloc
#define calloc h_calloc
#define realloc h_realloc
#define free h_free
#define memalign h_memalign
#define aligned_alloc h_aligned_alloc
#define posix_memalign h_posix_memalign
#define malloc_usable_size h_malloc_usable_size
#include "vg_heap.c"
#include <pthread.h>
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "heap: line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
enum { LIVE = 600, TURNS = 300000 };
static void *churn(void *arg) {
  uint64_t r = 88172645463325252u ^ (uintptr_t)arg * 977;
  struct { unsigned char *p; size_t n; unsigned char mark; } live[LIVE] = {0};
  for (int i = 0; i < TURNS; i++) {
    r ^= r << 13; r ^= r >> 7; r ^= r << 17;
    int k = (int)(r % LIVE);
    size_t n = (size_t)(r >> 20) % (i % 100 ? i % 7 ? 300 : 9000 : 400000);
    unsigned how = (unsigned)(r >> 60) % 5;
    unsigned char *p = live[k].p;
    if (p && live[k].n) CHECK(p[0] == live[k].mark && p[live[k].n / 2] == live[k].mark && p[live[k].n - 1] == live[k].mark);
    if (how == 4 && p) {
      size_t both = n < live[k].n ? n : live[k].n;
      CHECK((p = realloc(p, n ? n : 1)));
      if (both) CHECK(p[0] == live[k].mark && p[both - 1] == live[k].mark);
    } else {
      free(p);
      if (how == 0) { CHECK((p = calloc(1, n))); for (size_t j = 0; j < n; j++) CHECK(!p[j]); }
      else if (how == 1) { size_t a = (size_t)16 << (r >> 50) % 9; CHECK((p = memalign(a, n)) && (uintptr_t)p % a == 0); }
      else CHECK((p = malloc(n)));
    }
    CHECK((uintptr_t)p % 16 == 0 && malloc_usable_size(p) >= n);
    live[k].p = p; live[k].n = n; live[k].mark = (unsigned char)(r >> 40);
    memset(p, live[k].mark, n);
  }
  for (int k = 0; k < LIVE; k++) free(live[k].p);
  return NULL;
}
static atomic_int over;
static void *keep(void *arg) { while (!atomic_load(&over)) if (vg_heap_low()) CHECK(vg_heap_ready()); return arg; }
int main(void) {
  for (size_t n = 1; n < (size_t)1 << 31; n += 1 + n / 7) CHECK(bytes_of(kind_of(n)) >= n && (n == 1 || bytes_of(kind_of(n)) <= n + 15 + n / 4) && kind_of(n) < CLASSES && kind_of(bytes_of(kind_of(n))) == kind_of(n));
  vg_heap_warm(3 << 20);
  pthread_t t[4], ready;
  CHECK(!pthread_create(&ready, NULL, keep, NULL));
  for (uintptr_t i = 0; i < 4; i++) CHECK(!pthread_create(&t[i], NULL, churn, (void *)i));
  for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
  atomic_store(&over, 1);
  pthread_join(ready, NULL);
  while (vg_heap_ready()) {}
  CHECK(!vg_heap_low());
  size_t before = vg_heap_taken();
  void *big = malloc(3 << 20); free(big);
  size_t once = vg_heap_taken();
  for (int i = 0; i < 100; i++) { big = calloc(1, (3 << 20) - (size_t)i * 1000); CHECK(big); free(big); }
  CHECK(vg_heap_taken() == once && !malloc((size_t)1 << 40) && !calloc((size_t)1 << 40, (size_t)1 << 40));
  void *a; CHECK(posix_memalign(&a, 24, 8) == EINVAL && !posix_memalign(&a, 4096, 10) && (uintptr_t)a % 4096 == 0);
  free(a);
  printf("heap: ok, %zu MB taken\n", before >> 20);
}
