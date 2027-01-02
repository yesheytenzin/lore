#ifndef LANG_FRONTEND_HASH_H
#define LANG_FRONTEND_HASH_H

#include <stddef.h>
#include <stdint.h>

/* Self-contained SHA-256 used by frontend content/interface fingerprints and
 * the build cache so frontend-only test harnesses need no store objects. */
typedef struct {
  uint32_t state[8];
  uint64_t bitlen;
  uint8_t buf[64];
  size_t buflen;
} LangHash;

void lang_hash_init(LangHash *ctx);
void lang_hash_update(LangHash *ctx, const void *data, size_t len);
void lang_hash_final(LangHash *ctx, uint8_t out[32]);
void lang_hash_buf(const void *data, size_t len, uint8_t out[32]);

#endif /* LANG_FRONTEND_HASH_H */
