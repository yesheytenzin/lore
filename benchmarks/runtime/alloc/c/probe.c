#include <inttypes.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t *volatile sink;
static volatile uint64_t wrapped_bytes;
void *__real_malloc(size_t n);
void __real_free(void *p);
void *__wrap_malloc(size_t n) {
  void *p = __real_malloc(n);
  if (p != NULL) wrapped_bytes += malloc_usable_size(p);
  return p;
}
void __wrap_free(void *p) { __real_free(p); }

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t a = strtoull(argv[1], NULL, 10);
  uint64_t n = strtoull(argv[2], NULL, 10);
  uint64_t start = wrapped_bytes;
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; i++) {
    uint64_t *q = malloc(sizeof *q);
    if (q == NULL) return 1;
    *q = i + a;
    sink = q;
    acc ^= *q;
    free(q);
  }
  uint64_t used = wrapped_bytes - start;
  acc ^= a;
  printf("%" PRIu64 "\n", acc);
  printf("alloc_bytes=%" PRIu64 "\n", used);
  return 0;
}
