/* Bounded parser fuzz harness for runtime backtrace metadata (LBT1):
 * header validation, function entry lookup, string-table bounds and DWARF
 * CFI instruction decoding. Includes the reference implementation used to
 * generate librt's freestanding raw-backtrace helper. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

/* Prototype needed because the included runtime source is compiled with the
 * project's -Wmissing-prototypes flag. */
void __lang_bt_raw_impl(uint64_t fd, uint64_t pc, uint64_t sp, uint64_t fp,
                        const uint8_t *meta);

#include "../../src/runtime/backtrace_impl.c"

#define BT_FUZZ_MAX_INPUT (256u * 1024u)

static int read_file(const char *path, uint8_t **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long)sz > BT_FUZZ_MAX_INPUT) {
    fclose(f);
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  uint8_t *buf = (uint8_t *)calloc(n + 1u, 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  if (n > 0u && fread(buf, 1u, n, f) != n) {
    free(buf);
    fclose(f);
    return -1;
  }
  if (fclose(f) != 0) {
    free(buf);
    return -1;
  }
  *out = buf;
  *out_len = n;
  return 0;
}

static void report(const char *status, const char *code) {
  printf("status=%s code=%s\n", status, code != NULL ? code : "none");
}

int main(int argc, char **argv) {
  if (argc != 3 || strcmp(argv[1], "--input") != 0) {
    fprintf(stderr, "usage: bt_meta_harness --input FILE\n");
    return 2;
  }
  uint8_t *buf = NULL;
  size_t len = 0u;
  if (read_file(argv[2], &buf, &len) != 0 || len < 32u) {
    free(buf);
    report("reject", "none");
    return 0;
  }
  if (!bt_meta_valid(buf)) {
    free(buf);
    report("reject", "none");
    return 0;
  }
  uint64_t total = rd64(buf + 24u);
  if (total < 32u || total > (uint64_t)len) {
    free(buf);
    report("reject", "none");
    return 0;
  }
  uint32_t count = rd32(buf + 8u);
  uint64_t max_entries = (total - 32u) / 48u;
  if ((uint64_t)count > max_entries) {
    free(buf);
    report("reject", "none");
    return 0;
  }
  uint32_t cie_off = rd32(buf + 16u);
  uint32_t cie_len = rd32(buf + 20u);
  if ((uint64_t)cie_off + cie_len > total) {
    free(buf);
    report("reject", "none");
    return 0;
  }
  int fd = open("/dev/null", O_WRONLY);
  if (fd < 0) {
    free(buf);
    fprintf(stderr, "bt_meta_harness: cannot open /dev/null\n");
    return 2;
  }
  BtCfi st;
  cfi_init(&st);
  if (!bt_cfi_run(&st, buf + cie_off, cie_len, 0u, 0)) {
    close(fd);
    free(buf);
    report("reject", "none");
    return 0;
  }
  /* Exercise entry lookup, symbolization and every FDE CFI stream with the
   * declared table size enforced against the supplied buffer. */
  uint64_t probes[4] = {0u, 1u, total / 2u, total};
  if (count > 0u) {
    uint64_t first_start = rd64(buf + 32u);
    uint64_t first_size = rd64(buf + 40u);
    probes[0] = first_start;
    probes[1] = first_start + first_size / 2u;
  }
  const size_t probe_count = 4u;
  for (size_t p = 0u; p < probe_count; p++) {
    size_t found = 0u;
    if (bt_find_entry(buf, probes[p], &found)) {
      (void)bt_print_symbolized((uint64_t)fd, probes[p], buf);
    }
  }
  for (uint32_t i = 0u; i < count; i++) {
    size_t off = 32u + (size_t)i * 48u;
    uint64_t start = rd64(buf + off);
    uint64_t size = rd64(buf + off + 8u);
    uint32_t cfi_off = rd32(buf + off + 32u);
    uint32_t cfi_len = rd32(buf + off + 36u);
    if ((uint64_t)cfi_off + cfi_len > total) {
      continue;
    }
    BtCfi fde_state;
    cfi_init(&fde_state);
    (void)bt_cfi_run(&fde_state, buf + cfi_off, cfi_len,
                     size > 0u ? start + size / 2u : start, 1);
  }
  close(fd);
  free(buf);
  report("accept", "none");
  return 0;
}
