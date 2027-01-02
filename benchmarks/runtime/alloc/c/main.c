#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t *volatile sink;

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t a = strtoull(argv[1], NULL, 10);
  uint64_t n = strtoull(argv[2], NULL, 10);
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; i++) {
    uint64_t *q = malloc(sizeof *q);
    if (q == NULL) return 1;
    *q = i + a;
    sink = q;
    acc ^= *q;
    free(q);
  }
  acc ^= a;
  printf("%" PRIu64 "\n", acc);
  return 0;
}
