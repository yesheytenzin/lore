#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t a = strtoull(argv[1], NULL, 10);
  uint64_t n = strtoull(argv[2], NULL, 10);
  uint64_t x = a;
  uint64_t h = UINT64_C(2166136261);
  for (uint64_t i = 0; i < n; i++) {
    x = (x * UINT64_C(1103515245) + UINT64_C(12345)) % UINT64_C(2147483647);
    uint64_t b = x & UINT64_C(255);
    h = ((h ^ b) * UINT64_C(16777619)) & UINT64_C(4294967295);
  }
  printf("%" PRIu64 "\n", h);
  return 0;
}
