#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define N 20

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t seed = strtoull(argv[1], NULL, 10);
  uint64_t rounds = strtoull(argv[2], NULL, 10);
  double a[N * N], b[N * N], c[N * N];
  int64_t acc = 0;
  for (uint64_t r = 0; r < rounds; r++) {
    for (int32_t i = 0; i < N; i++) {
      for (int32_t j = 0; j < N; j++) {
        uint64_t av = ((uint64_t)i * 31 + (uint64_t)j * 17 + r * 13 + seed) % 89;
        uint64_t bv = ((uint64_t)i * 19 + (uint64_t)j * 29 + r * 7 + seed * 3) % 83;
        a[i * N + j] = (double)av;
        b[i * N + j] = (double)bv;
      }
    }
    for (int32_t i = 0; i < N; i++) {
      for (int32_t j = 0; j < N; j++) {
        double s = 0.0;
        for (int32_t k = 0; k < N; k++) {
          s += a[i * N + k] * b[k * N + j];
        }
        c[i * N + j] = s;
      }
    }
    for (int32_t i = 0; i < N; i++) {
      for (int32_t j = 0; j < N; j++) {
        acc = (acc + (int64_t)c[i * N + j]) % INT64_C(1000000007);
      }
    }
  }
  printf("%" PRId64 "\n", acc);
  return 0;
}
