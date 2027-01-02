#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define N 256

static void sift(uint64_t *a, int32_t start, int32_t end) {
  int32_t root = start;
  while (1) {
    int32_t child = root * 2 + 1;
    if (child > end) return;
    int32_t swap_i = root;
    if (a[swap_i] < a[child]) swap_i = child;
    if (child + 1 <= end && a[swap_i] < a[child + 1]) swap_i = child + 1;
    if (swap_i == root) return;
    uint64_t t = a[root];
    a[root] = a[swap_i];
    a[swap_i] = t;
    root = swap_i;
  }
}

static void heap_sort(uint64_t *a, int32_t n) {
  int32_t start = n / 2 - 1;
  while (start >= 0) {
    sift(a, start, n - 1);
    start--;
  }
  int32_t end = n - 1;
  while (end > 0) {
    uint64_t t = a[0];
    a[0] = a[end];
    a[end] = t;
    end--;
    sift(a, 0, end);
  }
}

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t seed = strtoull(argv[1], NULL, 10);
  uint64_t rounds = strtoull(argv[2], NULL, 10);
  uint64_t a[N];
  uint64_t acc = 0;
  uint64_t x = seed;
  for (uint64_t r = 0; r < rounds; r++) {
    for (int32_t i = 0; i < N; i++) {
      x = (x * UINT64_C(1103515245) + UINT64_C(12345)) % UINT64_C(2147483647);
      a[i] = x % UINT64_C(100000);
    }
    heap_sort(a, N);
    uint64_t sum = 0;
    for (int32_t i = 0; i < N; i++) sum += a[i];
    acc = (acc * UINT64_C(1000003) + sum) % UINT64_C(1000000007);
  }
  printf("%" PRIu64 "\n", acc);
  return 0;
}
