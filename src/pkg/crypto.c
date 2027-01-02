#include "pkg/pkg_internal.h"

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <stdio.h>
#include <string.h>

static int hex_val(int c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

int pkg_hex_decode_exact(const char *hex, unsigned char *out, size_t want,
                         size_t *out_len) {
  if (hex == NULL || out == NULL) {
    return 0;
  }
  size_t n = strlen(hex);
  if ((n & 1u) != 0 || n / 2u != want) {
    return 0;
  }
  for (size_t i = 0; i < want; i++) {
    int hi = hex_val((unsigned char)hex[i * 2u]);
    int lo = hex_val((unsigned char)hex[i * 2u + 1u]);
    if (hi < 0 || lo < 0) {
      return 0;
    }
    out[i] = (unsigned char)((hi << 4) | lo);
  }
  if (out_len != NULL) {
    *out_len = want;
  }
  return 1;
}

int pkg_ed25519_verify_hex(const char *pub_hex, const unsigned char *msg,
                           size_t msg_len, const char *sig_hex, char *err,
                           size_t err_sz) {
  if (pub_hex == NULL || sig_hex == NULL) {
    pkg_err_set(err, err_sz, "missing Ed25519 key or signature");
    return 0;
  }
  unsigned char pub[32];
  unsigned char sig[64];
  if (!pkg_hex_decode_exact(pub_hex, pub, sizeof(pub), NULL)) {
    pkg_err_set(err, err_sz,
                "invalid Ed25519 public key (expected 64 hex characters)");
    return 0;
  }
  if (!pkg_hex_decode_exact(sig_hex, sig, sizeof(sig), NULL)) {
    pkg_err_set(err, err_sz,
                "invalid Ed25519 signature (expected 128 hex characters)");
    return 0;
  }
  EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub,
                                               sizeof(pub));
  if (pkey == NULL) {
    pkg_err_set(err, err_sz, "cannot initialize Ed25519 public key");
    return 0;
  }
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (ctx == NULL) {
    EVP_PKEY_free(pkey);
    pkg_err_set(err, err_sz, "cannot initialize Ed25519 verification context");
    return 0;
  }
  int ok = 0;
  if (EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pkey) == 1) {
    int r = EVP_DigestVerify(ctx, sig, sizeof(sig), msg, msg_len);
    if (r == 1) {
      ok = 1;
    } else {
      pkg_err_set(err, err_sz, "Ed25519 signature verification failed");
    }
  } else {
    pkg_err_set(err, err_sz, "cannot start Ed25519 verification");
  }
  EVP_MD_CTX_free(ctx);
  EVP_PKEY_free(pkey);
  return ok;
}

int pkg_ed25519_sign_hex(const char *key_path, const unsigned char *msg,
                         size_t msg_len, char *sig_hex, size_t sig_sz,
                         char *err, size_t err_sz) {
  if (key_path == NULL || key_path[0] == '\0' || msg == NULL ||
      sig_hex == NULL || sig_sz < 129) {
    pkg_err_set(err, err_sz, "invalid Ed25519 signing arguments");
    return 0;
  }
  FILE *f = fopen(key_path, "rb");
  if (f == NULL) {
    pkg_err_set(err, err_sz, "cannot open Ed25519 private key '%s'",
                key_path);
    return 0;
  }
  EVP_PKEY *pkey = PEM_read_PrivateKey(f, NULL, NULL, NULL);
  fclose(f);
  if (pkey == NULL) {
    pkg_err_set(err, err_sz,
                "cannot read Ed25519 private key '%s' (expected PEM)",
                key_path);
    return 0;
  }
  if (EVP_PKEY_base_id(pkey) != EVP_PKEY_ED25519) {
    EVP_PKEY_free(pkey);
    pkg_err_set(err, err_sz, "private key '%s' is not an Ed25519 key",
                key_path);
    return 0;
  }
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (ctx == NULL) {
    EVP_PKEY_free(pkey);
    pkg_err_set(err, err_sz, "cannot initialize Ed25519 signing context");
    return 0;
  }
  unsigned char sig[64];
  size_t sig_len = sizeof(sig);
  int ok = 0;
  if (EVP_DigestSignInit(ctx, NULL, NULL, NULL, pkey) == 1 &&
      EVP_DigestSign(ctx, sig, &sig_len, msg, msg_len) == 1 &&
      sig_len == sizeof(sig)) {
    static const char hexdig[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(sig); i++) {
      sig_hex[i * 2] = hexdig[sig[i] >> 4];
      sig_hex[i * 2 + 1] = hexdig[sig[i] & 0x0f];
    }
    sig_hex[sizeof(sig) * 2] = '\0';
    ok = 1;
  } else {
    pkg_err_set(err, err_sz, "Ed25519 signing failed for '%s'", key_path);
  }
  EVP_MD_CTX_free(ctx);
  EVP_PKEY_free(pkey);
  return ok;
}
