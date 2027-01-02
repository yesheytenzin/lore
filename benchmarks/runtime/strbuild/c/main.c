#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const pieces[4] = {"alpha", "beta", "gamma", "delta"};

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  uint64_t a = strtoull(argv[1], NULL, 10);
  uint64_t n = strtoull(argv[2], NULL, 10);
  uint64_t x = a;
  char *s = malloc(1);
  if (s == NULL) return 1;
  s[0] = '\0';
  size_t len = 0;
  for (uint64_t i = 0; i < n; i++) {
    x = (x * UINT64_C(1103515245) + UINT64_C(12345)) % UINT64_C(2147483647);
    const char *piece = pieces[x % 4];
    size_t plen = strlen(piece);
    char *next = malloc(len + plen + 1);
    if (next == NULL) {
      free(s);
      return 1;
    }
    memcpy(next, s, len);
    memcpy(next + len, piece, plen);
    next[len + plen] = '\0';
    free(s);
    s = next;
    len += plen;
  }
  uint64_t h = UINT64_C(2166136261);
  for (size_t i = 0; i < len; i++) {
    h = ((h ^ (uint64_t)(unsigned char)s[i]) * UINT64_C(16777619)) & UINT64_C(4294967295);
  }
  printf("%" PRIu64 " %" PRIu64 "\n", (uint64_t)len, h);
  free(s);
  return 0;
}
