/* Compact public-domain-style SHA-256 for the content-addressed store.
 *
 * No external dependencies. Used for deterministic content keys (the API
 * exposes a 64-bit key) and for full 256-bit integrity verification of every
 * stored payload.
 */
#ifndef LANG_STORE_SHA256_H
#define LANG_STORE_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t state[8];
  uint64_t bitlen;
  uint8_t buf[64];
  size_t buflen;
} Sha256;

void sha256_init(Sha256 *ctx);
void sha256_update(Sha256 *ctx, const void *data, size_t len);
void sha256_final(Sha256 *ctx, uint8_t out[32]);
void sha256_buf(const void *data, size_t len, uint8_t out[32]);

#endif /* LANG_STORE_SHA256_H */
