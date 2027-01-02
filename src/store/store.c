#include "store/store.h"

#include "store/sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* ---- on-disk format constants ---------------------------------------- */

#define LOG_HDR_SIZE 16u
#define REC_HDR_SIZE 64u
#define IDX_HDR_SIZE 32u
#define IDX_ENTRY_SIZE 64u

#define LOG_VERSION 1u
#define IDX_VERSION 1u

/* Maximum number of live/index entries (bounded decoder). */
#define STORE_MAX_ENTRIES ((size_t)1u << 22)

static const uint8_t LOG_MAGIC[4] = {'L', 'S', 'T', 'R'};
static const uint8_t REC_MAGIC[4] = {'L', 'S', 'R', '1'};
static const uint8_t IDX_MAGIC[4] = {'L', 'S', 'I', 'X'};

#define REC_FLAG_DATA 0u
#define REC_FLAG_TOMBSTONE 1u

/* ---- little-endian helpers ------------------------------------------- */

static void put_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v) {
  unsigned i;
  for (i = 0; i < 8u; i++) {
    p[i] = (uint8_t)(v >> (i * 8u));
  }
}

static uint32_t get_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p) {
  uint64_t v = 0;
  unsigned i;
  for (i = 0; i < 8u; i++) {
    v |= ((uint64_t)p[i]) << (i * 8u);
  }
  return v;
}

/* ---- state ------------------------------------------------------------ */

typedef struct {
  uint64_t key;
  uint64_t offset;
  uint64_t len;
  uint32_t kind;
  uint8_t live;
  uint8_t digest[32];
  uint64_t last_use;
} Entry;

typedef struct {
  uint64_t key;
  uint32_t idx;
  uint8_t state; /* 0 empty, 1 used, 2 deleted */
} MapSlot;

struct Store {
  int dir_fd;
  int lock_fd;
  int log_fd;
  dev_t log_dev;
  ino_t log_ino;
  int have_ident;

  Entry *entries;
  size_t entry_count;
  size_t entry_cap;
  MapSlot *map;
  size_t map_cap;
  size_t map_occupied;
  size_t live_count;
  uint64_t live_bytes;

  uint64_t append_off;
  uint64_t synced_bytes;
  uint64_t last_use;
  uint64_t budget; /* 0 = unlimited */
  uint32_t tmp_counter;
  int dirty;

  /* Counters since open (deterministic, no wall clock). */
  uint64_t stat_evictions;
  uint64_t stat_compactions;
  uint64_t stat_truncated_bytes;
  uint64_t stat_corrupt_records;
  uint64_t stat_index_loads;
  uint64_t stat_index_rebuilds;

  pthread_mutex_t mu;
  char *root_path;
};

/* ---- low-level I/O ---------------------------------------------------- */

static int write_at_full(int fd, uint64_t off, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  uint64_t pos = off;
  size_t done = 0;
  if (off > (uint64_t)INT64_MAX) {
    return -1;
  }
  while (done < len) {
    ssize_t n = pwrite(fd, p + done, len - done, (off_t)(pos + done));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

static int read_at_full(int fd, uint64_t off, void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  uint64_t pos = off;
  size_t done = 0;
  if (off > (uint64_t)INT64_MAX) {
    return -1;
  }
  while (done < len) {
    ssize_t n = pread(fd, p + done, len - done, (off_t)(pos + done));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      return -1;
    }
    done += (size_t)n;
  }
  return 0;
}

static int truncate_to(int fd, uint64_t off) {
  if (off > (uint64_t)INT64_MAX) {
    return -1;
  }
  return ftruncate(fd, (off_t)off);
}

static void sync_dir_fd(int dir_fd) {
  (void)fsync(dir_fd);
}

/* ---- log/record/codec helpers ---------------------------------------- */

static void encode_log_header(uint8_t out[LOG_HDR_SIZE]) {
  memcpy(out, LOG_MAGIC, 4);
  put_le32(out + 4, LOG_VERSION);
  put_le32(out + 8, LOG_HDR_SIZE);
  put_le32(out + 12, 0u);
}

static int decode_log_header(const uint8_t h[LOG_HDR_SIZE]) {
  if (memcmp(h, LOG_MAGIC, 4) != 0) {
    return STORE_ERR_FORMAT;
  }
  if (get_le32(h + 4) != LOG_VERSION) {
    return STORE_ERR_VERSION;
  }
  if (get_le32(h + 8) != LOG_HDR_SIZE) {
    return STORE_ERR_FORMAT;
  }
  if (get_le32(h + 12) != 0u) {
    return STORE_ERR_FORMAT;
  }
  return STORE_OK;
}

static void encode_rec_header(uint8_t h[REC_HDR_SIZE], uint32_t flags,
                              uint32_t kind, uint64_t key, uint64_t len,
                              const uint8_t digest[32]) {
  memcpy(h, REC_MAGIC, 4);
  put_le32(h + 4, flags);
  put_le32(h + 8, kind);
  put_le32(h + 12, 0u);
  put_le64(h + 16, key);
  put_le64(h + 24, len);
  memcpy(h + 32, digest, 32);
}

typedef struct {
  uint32_t flags;
  uint32_t kind;
  uint64_t key;
  uint64_t len;
  uint8_t digest[32];
} RecHeader;

static int decode_rec_header(const uint8_t h[REC_HDR_SIZE], RecHeader *out) {
  if (memcmp(h, REC_MAGIC, 4) != 0) {
    return STORE_ERR_FORMAT;
  }
  out->flags = get_le32(h + 4);
  if (out->flags != REC_FLAG_DATA && out->flags != REC_FLAG_TOMBSTONE) {
    return STORE_ERR_FORMAT;
  }
  if (get_le32(h + 12) != 0u) {
    return STORE_ERR_FORMAT;
  }
  out->kind = get_le32(h + 8);
  out->key = get_le64(h + 16);
  out->len = get_le64(h + 24);
  memcpy(out->digest, h + 32, 32);
  if (out->flags == REC_FLAG_TOMBSTONE) {
    unsigned i;
    if (out->len != 0u) {
      return STORE_ERR_FORMAT;
    }
    for (i = 0; i < 32u; i++) {
      if (out->digest[i] != 0u) {
        return STORE_ERR_FORMAT;
      }
    }
  }
  return STORE_OK;
}

/* ---- map -------------------------------------------------------------- */

static uint64_t hash_key(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

static void map_insert_raw(MapSlot *slots, size_t cap, uint64_t key,
                           uint32_t idx, size_t *occupied) {
  size_t mask = cap - 1u;
  size_t h = (size_t)(hash_key(key) & (uint64_t)mask);
  while (slots[h].state == 1u) {
    h = (h + 1u) & mask;
  }
  if (slots[h].state == 0u) {
    if (occupied != NULL) {
      (*occupied)++;
    }
  }
  slots[h].key = key;
  slots[h].idx = idx;
  slots[h].state = 1u;
}

static int map_rehash(Store *s, size_t new_cap) {
  MapSlot *slots;
  size_t i;
  size_t occupied = 0;

  slots = (MapSlot *)calloc(new_cap, sizeof(MapSlot));
  if (slots == NULL) {
    return STORE_ERR_NOMEM;
  }
  for (i = 0; i < s->map_cap; i++) {
    if (s->map[i].state == 1u) {
      map_insert_raw(slots, new_cap, s->map[i].key, s->map[i].idx,
                     &occupied);
    }
  }
  free(s->map);
  s->map = slots;
  s->map_cap = new_cap;
  s->map_occupied = occupied;
  return STORE_OK;
}

static int map_ensure(Store *s) {
  size_t needed;
  if (s->map_cap == 0) {
    return map_rehash(s, 64u);
  }
  if ((s->map_occupied + 1u) * 10u < s->map_cap * 7u) {
    return STORE_OK;
  }
  if (s->map_cap > STORE_MAX_ENTRIES * 2u) {
    return STORE_ERR_NOMEM;
  }
  needed = s->map_cap * 2u;
  if (needed < s->map_cap) {
    return STORE_ERR_NOMEM;
  }
  return map_rehash(s, needed);
}

static int map_find(const Store *s, uint64_t key, size_t *idx_out) {
  size_t mask;
  size_t h;
  if (s->map_cap == 0) {
    return 0;
  }
  mask = s->map_cap - 1u;
  h = (size_t)(hash_key(key) & (uint64_t)mask);
  for (;;) {
    const MapSlot *slot = &s->map[h];
    if (slot->state == 0u) {
      return 0;
    }
    if (slot->state == 1u && slot->key == key) {
      *idx_out = (size_t)slot->idx;
      return 1;
    }
    h = (h + 1u) & mask;
  }
}

static void map_delete(Store *s, uint64_t key) {
  size_t mask;
  size_t h;
  if (s->map_cap == 0) {
    return;
  }
  mask = s->map_cap - 1u;
  h = (size_t)(hash_key(key) & (uint64_t)mask);
  for (;;) {
    MapSlot *slot = &s->map[h];
    if (slot->state == 0u) {
      return;
    }
    if (slot->state == 1u && slot->key == key) {
      slot->state = 2u;
      return;
    }
    h = (h + 1u) & mask;
  }
}

/* ---- entry table ------------------------------------------------------ */

static void state_clear(Store *s) {
  free(s->entries);
  free(s->map);
  s->entries = NULL;
  s->entry_count = 0;
  s->entry_cap = 0;
  s->map = NULL;
  s->map_cap = 0;
  s->map_occupied = 0;
  s->live_count = 0;
  s->live_bytes = 0;
}

static int rebuild_map(Store *s) {
  size_t cap = 64u;
  size_t i;
  size_t occupied = 0;

  while (cap * 7u / 10u <= s->entry_count && cap < STORE_MAX_ENTRIES * 2u) {
    if (cap > SIZE_MAX / 2u) {
      return STORE_ERR_NOMEM;
    }
    cap *= 2u;
  }
  free(s->map);
  s->map = (MapSlot *)calloc(cap, sizeof(MapSlot));
  if (s->map == NULL) {
    s->map_cap = 0;
    s->map_occupied = 0;
    return STORE_ERR_NOMEM;
  }
  s->map_cap = cap;
  s->map_occupied = 0;
  for (i = 0; i < s->entry_count; i++) {
    if (s->entries[i].live != 0u) {
      map_insert_raw(s->map, cap, s->entries[i].key, (uint32_t)i, &occupied);
    }
  }
  s->map_occupied = occupied;
  return STORE_OK;
}

/* Insert or update key. If check_collision is nonzero, a live key with a
 * different full digest is rejected (returns 1, meaning "skipped collision").
 * Returns 0 on success, 1 on collision skip, negative on error. */
static int state_put_entry(Store *s, uint64_t key, uint32_t kind,
                           uint64_t offset, uint64_t len,
                           const uint8_t digest[32], int check_collision) {
  size_t idx = 0;
  if (map_find(s, key, &idx)) {
    Entry *e = &s->entries[idx];
    if (check_collision != 0 &&
        memcmp(e->digest, digest, 32) != 0) {
      return 1;
    }
    if (len >= e->len) {
      s->live_bytes += len - e->len;
    } else {
      s->live_bytes -= e->len - len;
    }
    e->offset = offset;
    e->len = len;
    e->kind = kind;
    memcpy(e->digest, digest, 32);
    e->live = 1u;
    e->last_use = ++s->last_use;
    return 0;
  }
  if (s->entry_count >= STORE_MAX_ENTRIES) {
    return STORE_ERR_RANGE;
  }
  if (s->entry_count == s->entry_cap) {
    size_t new_cap = s->entry_cap == 0 ? 64u : s->entry_cap * 2u;
    Entry *grown;
    if (new_cap > STORE_MAX_ENTRIES) {
      new_cap = STORE_MAX_ENTRIES;
    }
    if (new_cap <= s->entry_cap) {
      return STORE_ERR_NOMEM;
    }
    grown = (Entry *)realloc(s->entries, new_cap * sizeof(Entry));
    if (grown == NULL) {
      return STORE_ERR_NOMEM;
    }
    s->entries = grown;
    s->entry_cap = new_cap;
  }
  {
    int r = map_ensure(s);
    if (r < 0) {
      return r;
    }
  }
  idx = s->entry_count++;
  memset(&s->entries[idx], 0, sizeof(Entry));
  s->entries[idx].key = key;
  s->entries[idx].offset = offset;
  s->entries[idx].len = len;
  s->entries[idx].kind = kind;
  s->entries[idx].live = 1u;
  memcpy(s->entries[idx].digest, digest, 32);
  s->entries[idx].last_use = ++s->last_use;
  map_insert_raw(s->map, s->map_cap, key, (uint32_t)idx, &s->map_occupied);
  s->live_count++;
  s->live_bytes += len;
  return 0;
}

static void state_remove_key(Store *s, uint64_t key) {
  size_t idx = 0;
  if (map_find(s, key, &idx)) {
    Entry *e = &s->entries[idx];
    if (e->live != 0u) {
      e->live = 0u;
      s->live_count--;
      s->live_bytes -= e->len;
    }
    map_delete(s, key);
  }
}

/* ---- scanning / recovery --------------------------------------------- */

/* Scan records in [start, file_size). Structurally invalid trailing bytes
 * stop the scan at the record start (reported via *end_out and
 * *truncated_out = 1). Records with a valid header but mismatched content
 * digest are skipped (not indexed). */
static int scan_range(Store *s, uint64_t start, uint64_t file_size,
                      uint64_t *end_out, int *truncated_out) {
  uint64_t off = start;
  uint8_t buf[4096];

  *truncated_out = 0;
  while (off < file_size) {
    uint64_t remain = file_size - off;
    uint8_t hdr[REC_HDR_SIZE];
    RecHeader rh;
    int r;

    if (remain < REC_HDR_SIZE) {
      *end_out = off;
      *truncated_out = 1;
      return STORE_OK;
    }
    if (read_at_full(s->log_fd, off, hdr, REC_HDR_SIZE) != 0) {
      return STORE_ERR_IO;
    }
    if (decode_rec_header(hdr, &rh) != STORE_OK) {
      *end_out = off;
      *truncated_out = 1;
      return STORE_OK;
    }
    if (rh.len > STORE_MAX_PAYLOAD || rh.len > remain - REC_HDR_SIZE) {
      *end_out = off;
      *truncated_out = 1;
      return STORE_OK;
    }
    if (rh.flags == REC_FLAG_TOMBSTONE) {
      if (rh.len != 0u) {
        *end_out = off;
        *truncated_out = 1;
        return STORE_OK;
      }
      state_remove_key(s, rh.key);
      off += REC_HDR_SIZE;
      continue;
    }

    /* Data record: verify key prefix and full digest before indexing. */
    if (get_le64(rh.digest) != rh.key) {
      s->stat_corrupt_records++;
      off += REC_HDR_SIZE + rh.len;
      continue;
    }
    {
      Sha256 sha;
      uint8_t digest[32];
      uint64_t remaining = rh.len;
      uint64_t pos = off + REC_HDR_SIZE;
      int bad = 0;

      sha256_init(&sha);
      while (remaining > 0u) {
        size_t chunk = remaining > (uint64_t)sizeof(buf)
                           ? sizeof(buf)
                           : (size_t)remaining;
        if (read_at_full(s->log_fd, pos, buf, chunk) != 0) {
          return STORE_ERR_IO;
        }
        sha256_update(&sha, buf, chunk);
        pos += chunk;
        remaining -= chunk;
      }
      sha256_final(&sha, digest);
      if (memcmp(digest, rh.digest, 32) != 0) {
        bad = 1;
        s->stat_corrupt_records++;
      }
      if (bad == 0) {
        r = state_put_entry(s, rh.key, rh.kind, off, rh.len, rh.digest, 1);
        if (r < 0) {
          return r;
        }
        /* r == 1 is a 64-bit key collision with different digest: skip. */
      }
    }
    off += REC_HDR_SIZE + rh.len;
  }
  *end_out = off;
  return STORE_OK;
}

static int load_log_header(int fd, uint8_t hdr[LOG_HDR_SIZE]) {
  int r;
  if (read_at_full(fd, 0, hdr, LOG_HDR_SIZE) != 0) {
    return STORE_ERR_FORMAT;
  }
  r = decode_log_header(hdr);
  return r;
}

/* Verify that the log record at `off` is a data record with the exact
 * header metadata claimed by an index entry, and that its payload hashes to
 * the claimed 32-byte digest. Returns 1 valid, 0 invalid, negative on IO. */
static int verify_data_record(Store *s, uint64_t off, uint64_t key,
                              uint32_t kind, uint64_t len,
                              const uint8_t digest[32]) {
  uint8_t hdr[REC_HDR_SIZE];
  RecHeader rh;
  uint8_t buf[8192];
  Sha256 sha;
  uint8_t actual[32];
  uint64_t remaining = len;
  uint64_t pos = off + REC_HDR_SIZE;

  if (read_at_full(s->log_fd, off, hdr, REC_HDR_SIZE) != 0) {
    return STORE_ERR_IO;
  }
  if (decode_rec_header(hdr, &rh) != STORE_OK ||
      rh.flags != REC_FLAG_DATA || rh.key != key || rh.kind != kind ||
      rh.len != len || memcmp(rh.digest, digest, 32) != 0) {
    return 0;
  }
  sha256_init(&sha);
  while (remaining > 0u) {
    size_t chunk = remaining > (uint64_t)sizeof(buf)
                       ? sizeof(buf)
                       : (size_t)remaining;
    if (read_at_full(s->log_fd, pos, buf, chunk) != 0) {
      return STORE_ERR_IO;
    }
    sha256_update(&sha, buf, chunk);
    pos += chunk;
    remaining -= chunk;
  }
  sha256_final(&sha, actual);
  if (memcmp(actual, digest, 32) != 0) {
    return 0;
  }
  return 1;
}

/* Try to load store.idx. Returns 1 if loaded, 0 if missing/invalid (caller
 * rebuilds from the log), or negative on fatal error. An index is trusted
 * only after its header matches the log, its entries are strictly sorted by
 * key (deterministic layout), and every indexed record's header and full
 * payload digest verify against the bytes on disk. */
static int load_index(Store *s, uint64_t log_size,
                      const uint8_t log_hdr[LOG_HDR_SIZE],
                      uint64_t *synced_out) {
  int fd;
  struct stat st;
  uint8_t hdr[IDX_HDR_SIZE];
  uint8_t log_hash[32];
  uint64_t count;
  uint64_t log_bytes;
  uint64_t i;
  uint64_t prev_key = 0;
  size_t expected;

  fd = openat(s->dir_fd, "store.idx", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    return 0;
  }
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    close(fd);
    return 0;
  }
  if ((uint64_t)st.st_size < IDX_HDR_SIZE) {
    close(fd);
    return 0;
  }
  if (read_at_full(fd, 0, hdr, IDX_HDR_SIZE) != 0) {
    close(fd);
    return 0;
  }
  if (memcmp(hdr, IDX_MAGIC, 4) != 0 || get_le32(hdr + 4) != IDX_VERSION) {
    close(fd);
    return 0;
  }
  count = get_le64(hdr + 8);
  log_bytes = get_le64(hdr + 16);
  if (count > (uint64_t)STORE_MAX_ENTRIES) {
    close(fd);
    return 0;
  }
  if (count > ((uint64_t)SIZE_MAX - IDX_HDR_SIZE) / IDX_ENTRY_SIZE) {
    close(fd);
    return 0;
  }
  expected = IDX_HDR_SIZE + (size_t)count * IDX_ENTRY_SIZE;
  if ((uint64_t)st.st_size != (uint64_t)expected) {
    close(fd);
    return 0;
  }
  if (log_bytes < LOG_HDR_SIZE || log_bytes > log_size) {
    close(fd);
    return 0;
  }
  sha256_buf(log_hdr, LOG_HDR_SIZE, log_hash);
  if (get_le64(hdr + 24) != get_le64(log_hash)) {
    close(fd);
    return 0;
  }
  if (log_bytes < log_size) {
    uint8_t magic[4];
    if (read_at_full(s->log_fd, log_bytes, magic, 4) != 0 ||
        memcmp(magic, REC_MAGIC, 4) != 0) {
      close(fd);
      return 0;
    }
  }

  for (i = 0; i < count; i++) {
    uint8_t eh[IDX_ENTRY_SIZE];
    uint64_t key, offset, len;
    uint32_t kind;
    int r;
    if (read_at_full(fd, IDX_HDR_SIZE + i * IDX_ENTRY_SIZE, eh,
                     IDX_ENTRY_SIZE) != 0) {
      close(fd);
      state_clear(s);
      return 0;
    }
    key = get_le64(eh);
    kind = get_le32(eh + 8);
    offset = get_le64(eh + 16);
    len = get_le64(eh + 24);
    if (get_le32(eh + 12) != 0u) {
      close(fd);
      state_clear(s);
      return 0;
    }
    if (i > 0u && key <= prev_key) {
      /* Index entries must be in strictly ascending key order. */
      close(fd);
      state_clear(s);
      return 0;
    }
    prev_key = key;
    if (offset < LOG_HDR_SIZE || len > STORE_MAX_PAYLOAD ||
        offset > log_bytes || log_bytes - offset < REC_HDR_SIZE ||
        len > log_bytes - offset - REC_HDR_SIZE) {
      close(fd);
      state_clear(s);
      return 0;
    }
    r = verify_data_record(s, offset, key, kind, len, eh + 32);
    if (r < 0) {
      close(fd);
      state_clear(s);
      return r;
    }
    if (r == 0) {
      close(fd);
      state_clear(s);
      return 0;
    }
    r = state_put_entry(s, key, kind, offset, len, eh + 32, 0);
    if (r < 0) {
      close(fd);
      state_clear(s);
      return r;
    }
  }
  close(fd);
  *synced_out = log_bytes;
  s->stat_index_loads++;
  return 1;
}

static int load_from_file(Store *s, uint64_t file_size) {
  uint8_t log_hdr[LOG_HDR_SIZE];
  int r;
  uint64_t synced = LOG_HDR_SIZE;
  int loaded;
  uint64_t end = LOG_HDR_SIZE;
  int truncated = 0;

  state_clear(s);
  if (file_size < LOG_HDR_SIZE) {
    return STORE_ERR_FORMAT;
  }
  r = load_log_header(s->log_fd, log_hdr);
  if (r < 0) {
    return r;
  }
  loaded = load_index(s, file_size, log_hdr, &synced);
  if (loaded < 0) {
    state_clear(s);
    return loaded;
  }
  if (loaded == 0) {
    synced = LOG_HDR_SIZE;
    s->stat_index_rebuilds++;
  }
  r = scan_range(s, synced, file_size, &end, &truncated);
  if (r < 0) {
    state_clear(s);
    return r;
  }
  if (end < file_size && truncated != 0) {
    if (truncate_to(s->log_fd, end) != 0) {
      return STORE_ERR_IO;
    }
    if (fsync(s->log_fd) != 0) {
      return STORE_ERR_IO;
    }
    s->stat_truncated_bytes += file_size - end;
  }
  s->append_off = end;
  s->synced_bytes = end;
  s->dirty = (loaded == 0 || end != synced) ? 1 : 0;
  return STORE_OK;
}

static int refresh_locked(Store *s) {
  struct stat st_path;
  struct stat st_fd;

  if (fstatat(s->dir_fd, "store.log", &st_path, AT_SYMLINK_NOFOLLOW) != 0) {
    return STORE_ERR_IO;
  }
  if (!S_ISREG(st_path.st_mode)) {
    return STORE_ERR_FORMAT;
  }
  if (s->have_ident == 0 || st_path.st_dev != s->log_dev ||
      st_path.st_ino != s->log_ino) {
    int nfd = openat(s->dir_fd, "store.log",
                     O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    uint64_t size;
    int r;
    if (nfd < 0) {
      return STORE_ERR_IO;
    }
    if (fstat(nfd, &st_fd) != 0 || !S_ISREG(st_fd.st_mode) ||
        st_fd.st_size < 0) {
      close(nfd);
      return STORE_ERR_FORMAT;
    }
    close(s->log_fd);
    s->log_fd = nfd;
    s->log_dev = st_fd.st_dev;
    s->log_ino = st_fd.st_ino;
    s->have_ident = 1;
    size = (uint64_t)st_fd.st_size;
    r = load_from_file(s, size);
    return r;
  }
  if (fstat(s->log_fd, &st_fd) != 0 || st_fd.st_size < 0) {
    return STORE_ERR_IO;
  }
  {
    uint64_t size = (uint64_t)st_fd.st_size;
    if (size < LOG_HDR_SIZE) {
      return STORE_ERR_FORMAT;
    }
    if (size < s->synced_bytes) {
      return load_from_file(s, size);
    }
    if (size == s->synced_bytes) {
      return STORE_OK;
    }
    {
      uint64_t end = s->synced_bytes;
      int truncated = 0;
      int r = scan_range(s, s->synced_bytes, size, &end, &truncated);
      if (r < 0) {
        return r;
      }
      if (end < size) {
        if (truncate_to(s->log_fd, end) != 0) {
          return STORE_ERR_IO;
        }
        if (fsync(s->log_fd) != 0) {
          return STORE_ERR_IO;
        }
        s->stat_truncated_bytes += size - end;
      }
      s->append_off = end;
      s->synced_bytes = end;
      s->dirty = 1;
    }
  }
  return STORE_OK;
}

/* ---- appending -------------------------------------------------------- */

static int append_record(Store *s, uint32_t flags, uint32_t kind,
                         uint64_t key, const void *payload, uint64_t len,
                         const uint8_t digest[32], uint64_t *off_out) {
  uint8_t hdr[REC_HDR_SIZE];
  uint64_t old = s->append_off;

  if (old > (uint64_t)INT64_MAX - REC_HDR_SIZE ||
      len > (uint64_t)INT64_MAX - old - REC_HDR_SIZE) {
    return STORE_ERR_RANGE;
  }
  encode_rec_header(hdr, flags, kind, key, len, digest);
  if (write_at_full(s->log_fd, old, hdr, REC_HDR_SIZE) != 0) {
    (void)truncate_to(s->log_fd, old);
    (void)fsync(s->log_fd);
    return STORE_ERR_IO;
  }
  if (len > 0u) {
    if (write_at_full(s->log_fd, old + REC_HDR_SIZE, payload,
                      (size_t)len) != 0) {
      (void)truncate_to(s->log_fd, old);
      (void)fsync(s->log_fd);
      return STORE_ERR_IO;
    }
  }
  if (fsync(s->log_fd) != 0) {
    (void)truncate_to(s->log_fd, old);
    (void)fsync(s->log_fd);
    return STORE_ERR_IO;
  }
  if (off_out != NULL) {
    *off_out = old;
  }
  s->append_off = old + REC_HDR_SIZE + len;
  s->synced_bytes = s->append_off;
  return STORE_OK;
}

static int append_tombstone(Store *s, uint64_t key) {
  uint8_t zero[32];
  memset(zero, 0, sizeof(zero));
  return append_record(s, REC_FLAG_TOMBSTONE, 0u, key, NULL, 0u, zero, NULL);
}

/* ---- lock helpers ----------------------------------------------------- */

static int lock_acquire_mode(Store *s, int op) {
  while (flock(s->lock_fd, op) != 0) {
    if (errno == EINTR) {
      continue;
    }
    return STORE_ERR_IO;
  }
  return STORE_OK;
}

static int lock_acquire(Store *s) {
  return lock_acquire_mode(s, LOCK_EX);
}

static void lock_release(Store *s) {
  while (flock(s->lock_fd, LOCK_UN) != 0 && errno == EINTR) {
  }
}

/* ---- atomic temp files / index / compaction -------------------------- */

static int create_temp_file(Store *s, const char *prefix, char *name_out,
                            size_t name_sz) {
  unsigned attempt;
  for (attempt = 0; attempt < 128u; attempt++) {
    int n;
    int fd;
    s->tmp_counter++;
    n = snprintf(name_out, name_sz, "%s.tmp.%ld.%u", prefix, (long)getpid(),
                 (unsigned)s->tmp_counter);
    if (n < 0 || (size_t)n >= name_sz) {
      return STORE_ERR_RANGE;
    }
    fd = openat(s->dir_fd, name_out,
                O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
      return fd;
    }
    if (errno != EEXIST) {
      return STORE_ERR_IO;
    }
  }
  return STORE_ERR_IO;
}

static int cmp_entry_key(const void *a, const void *b);

static int write_index_locked(Store *s) {
  char tmpname[128];
  int fd;
  uint8_t hdr[IDX_HDR_SIZE];
  uint8_t log_hdr[LOG_HDR_SIZE];
  uint8_t log_hash[32];
  uint64_t off = 0;
  Entry *sorted = NULL;
  size_t nlive = 0;
  size_t i;
  int r;

  /* Deterministic index layout: live entries sorted strictly by key. */
  if (s->live_count > 0u) {
    sorted = (Entry *)malloc(s->live_count * sizeof(Entry));
    if (sorted == NULL) {
      return STORE_ERR_NOMEM;
    }
    for (i = 0; i < s->entry_count; i++) {
      if (s->entries[i].live != 0u) {
        sorted[nlive++] = s->entries[i];
      }
    }
    if (nlive > 1u) {
      qsort(sorted, nlive, sizeof(Entry), cmp_entry_key);
    }
  }

  fd = create_temp_file(s, "store.idx", tmpname, sizeof(tmpname));
  if (fd < 0) {
    free(sorted);
    return fd;
  }
  if (read_at_full(s->log_fd, 0, log_hdr, LOG_HDR_SIZE) != 0) {
    close(fd);
    (void)unlinkat(s->dir_fd, tmpname, 0);
    free(sorted);
    return STORE_ERR_IO;
  }
  sha256_buf(log_hdr, LOG_HDR_SIZE, log_hash);
  memcpy(hdr, IDX_MAGIC, 4);
  put_le32(hdr + 4, IDX_VERSION);
  put_le64(hdr + 8, (uint64_t)nlive);
  put_le64(hdr + 16, s->append_off);
  put_le64(hdr + 24, get_le64(log_hash));
  if (write_at_full(fd, off, hdr, IDX_HDR_SIZE) != 0) {
    r = STORE_ERR_IO;
    goto fail;
  }
  off += IDX_HDR_SIZE;
  for (i = 0; i < nlive; i++) {
    const Entry *e = &sorted[i];
    uint8_t eh[IDX_ENTRY_SIZE];
    memset(eh, 0, sizeof(eh));
    put_le64(eh, e->key);
    put_le32(eh + 8, e->kind);
    put_le64(eh + 16, e->offset);
    put_le64(eh + 24, e->len);
    memcpy(eh + 32, e->digest, 32);
    if (write_at_full(fd, off, eh, IDX_ENTRY_SIZE) != 0) {
      r = STORE_ERR_IO;
      goto fail;
    }
    off += IDX_ENTRY_SIZE;
  }
  if (fsync(fd) != 0) {
    r = STORE_ERR_IO;
    goto fail;
  }
  if (close(fd) != 0) {
    (void)unlinkat(s->dir_fd, tmpname, 0);
    free(sorted);
    return STORE_ERR_IO;
  }
  if (renameat(s->dir_fd, tmpname, s->dir_fd, "store.idx") != 0) {
    (void)unlinkat(s->dir_fd, tmpname, 0);
    free(sorted);
    return STORE_ERR_IO;
  }
  sync_dir_fd(s->dir_fd);
  free(sorted);
  s->dirty = 0;
  return STORE_OK;

fail:
  close(fd);
  (void)unlinkat(s->dir_fd, tmpname, 0);
  free(sorted);
  return r;
}

static int cmp_entry_key(const void *a, const void *b) {
  const Entry *ea = (const Entry *)a;
  const Entry *eb = (const Entry *)b;
  if (ea->key < eb->key) {
    return -1;
  }
  if (ea->key > eb->key) {
    return 1;
  }
  return 0;
}

static int evict_one_lru(Store *s, uint64_t exclude_key) {
  size_t i;
  int found = 0;
  size_t victim = 0;
  uint64_t best_use = 0;

  for (i = 0; i < s->entry_count; i++) {
    const Entry *e = &s->entries[i];
    if (e->live == 0u || e->key == exclude_key) {
      continue;
    }
    if (found == 0 || e->last_use < best_use) {
      found = 1;
      victim = i;
      best_use = e->last_use;
    }
  }
  if (found == 0) {
    return 0;
  }
  {
    uint64_t key = s->entries[victim].key;
    int r = append_tombstone(s, key);
    if (r < 0) {
      return r;
    }
    state_remove_key(s, key);
    s->stat_evictions++;
    s->dirty = 1;
    return 1;
  }
}

static int enforce_budget(Store *s, uint64_t exclude_key) {
  if (s->budget == 0u) {
    return STORE_OK;
  }
  while (s->live_bytes > s->budget) {
    int r = evict_one_lru(s, exclude_key);
    if (r < 0) {
      return r;
    }
    if (r == 0) {
      break;
    }
  }
  return STORE_OK;
}

static int compact_locked(Store *s) {
  char tmpname[128];
  int tmpfd;
  uint8_t log_hdr[LOG_HDR_SIZE];
  uint8_t rec_hdr[REC_HDR_SIZE];
  Entry *live = NULL;
  size_t nlive = 0;
  size_t i;
  size_t kept = 0;
  uint64_t new_off = LOG_HDR_SIZE;
  uint64_t new_bytes = 0;
  int r;

  r = refresh_locked(s);
  if (r < 0) {
    return r;
  }
  if (s->live_count > 0u) {
    live = (Entry *)malloc(s->live_count * sizeof(Entry));
    if (live == NULL) {
      return STORE_ERR_NOMEM;
    }
  }
  for (i = 0; i < s->entry_count; i++) {
    if (s->entries[i].live != 0u) {
      live[nlive++] = s->entries[i];
    }
  }
  if (nlive > 1u) {
    qsort(live, nlive, sizeof(Entry), cmp_entry_key);
  }

  tmpfd = create_temp_file(s, "store.log", tmpname, sizeof(tmpname));
  if (tmpfd < 0) {
    free(live);
    return tmpfd;
  }
  encode_log_header(log_hdr);
  if (write_at_full(tmpfd, 0, log_hdr, LOG_HDR_SIZE) != 0) {
    r = STORE_ERR_IO;
    goto fail;
  }

  for (i = 0; i < nlive; i++) {
    Entry *e = &live[i];
    uint64_t rec_start = new_off;
    uint64_t src = e->offset + REC_HDR_SIZE;
    uint64_t dst = rec_start + REC_HDR_SIZE;
    uint64_t remaining = e->len;
    uint8_t buf[8192];
    uint8_t digest[32];
    Sha256 sha;

    encode_rec_header(rec_hdr, REC_FLAG_DATA, e->kind, e->key, e->len,
                      e->digest);
    if (write_at_full(tmpfd, rec_start, rec_hdr, REC_HDR_SIZE) != 0) {
      r = STORE_ERR_IO;
      goto fail;
    }
    sha256_init(&sha);
    while (remaining > 0u) {
      size_t chunk = remaining > (uint64_t)sizeof(buf)
                         ? sizeof(buf)
                         : (size_t)remaining;
      if (read_at_full(s->log_fd, src, buf, chunk) != 0) {
        r = STORE_ERR_IO;
        goto fail;
      }
      sha256_update(&sha, buf, chunk);
      if (write_at_full(tmpfd, dst, buf, chunk) != 0) {
        r = STORE_ERR_IO;
        goto fail;
      }
      src += chunk;
      dst += chunk;
      remaining -= chunk;
    }
    sha256_final(&sha, digest);
    if (memcmp(digest, e->digest, 32) != 0) {
      /* Corrupt source record: drop it from the compacted log. */
      if (truncate_to(tmpfd, rec_start) != 0) {
        r = STORE_ERR_IO;
        goto fail;
      }
      continue;
    }
    live[kept] = *e;
    live[kept].offset = rec_start;
    live[kept].live = 1u;
    kept++;
    new_bytes += e->len;
    new_off += REC_HDR_SIZE + e->len;
  }

  if (fsync(tmpfd) != 0) {
    r = STORE_ERR_IO;
    goto fail;
  }
  if (renameat(s->dir_fd, tmpname, s->dir_fd, "store.log") != 0) {
    r = STORE_ERR_IO;
    goto fail;
  }
  {
    struct stat st_new;
    if (fstat(tmpfd, &st_new) != 0) {
      /* The rename already succeeded; the fd is still usable, identify via
       * a fresh stat of the path if needed. */
      close(tmpfd);
      close(s->log_fd);
      s->have_ident = 0;
      free(live);
      sync_dir_fd(s->dir_fd);
      return STORE_ERR_IO;
    }
    close(s->log_fd);
    s->log_fd = tmpfd;
    s->log_dev = st_new.st_dev;
    s->log_ino = st_new.st_ino;
    s->have_ident = 1;
  }
  sync_dir_fd(s->dir_fd);

  /* Rebuild in-memory state from the compacted, sorted, verified array. */
  free(s->entries);
  free(s->map);
  s->entries = live;
  s->entry_count = kept;
  s->entry_cap = nlive;
  s->map = NULL;
  s->map_cap = 0;
  s->map_occupied = 0;
  s->live_count = kept;
  s->live_bytes = new_bytes;
  s->append_off = new_off;
  s->synced_bytes = new_off;
  s->dirty = 1;
  r = rebuild_map(s);
  if (r < 0) {
    return r;
  }
  s->stat_compactions++;
  return write_index_locked(s);

fail:
  close(tmpfd);
  (void)unlinkat(s->dir_fd, tmpname, 0);
  free(live);
  return r;
}

/* Remove stale temporary files left by a crashed writer. Caller holds the
 * exclusive store lock, so no live process owns a temp file. */
static void cleanup_stale_temps(Store *s) {
  int dupfd = dup(s->dir_fd);
  DIR *d;
  struct dirent *ent;
  if (dupfd < 0) {
    return;
  }
  d = fdopendir(dupfd);
  if (d == NULL) {
    close(dupfd);
    return;
  }
  while ((ent = readdir(d)) != NULL) {
    const char *name = ent->d_name;
    if (strncmp(name, "store.log.tmp.", 14u) == 0 ||
        strncmp(name, "store.idx.tmp.", 14u) == 0) {
      (void)unlinkat(s->dir_fd, name, 0);
    }
  }
  closedir(d);
}

/* Prepare a read-only operation: take a shared lock when the cached log is
 * unchanged (allowing concurrent readers), otherwise upgrade to the exclusive
 * lock and run the normal refresh/recovery path. On OK the lock is held and
 * *exclusive_out reports which mode; caller always calls lock_release(). */
static int prepare_read_locked(Store *s, int *exclusive_out) {
  struct stat st_path;
  struct stat st_fd;
  *exclusive_out = 0;
  if (lock_acquire_mode(s, LOCK_SH) != 0) {
    return STORE_ERR_IO;
  }
  if (s->have_ident != 0 && s->synced_bytes >= LOG_HDR_SIZE &&
      fstatat(s->dir_fd, "store.log", &st_path, AT_SYMLINK_NOFOLLOW) == 0 &&
      S_ISREG(st_path.st_mode) && st_path.st_dev == s->log_dev &&
      st_path.st_ino == s->log_ino && fstat(s->log_fd, &st_fd) == 0 &&
      st_fd.st_size >= 0 &&
      (uint64_t)st_fd.st_size == s->synced_bytes) {
    return STORE_OK;
  }
  lock_release(s);
  if (lock_acquire(s) != 0) {
    return STORE_ERR_IO;
  }
  {
    int r = refresh_locked(s);
    if (r < 0) {
      lock_release(s);
      return r;
    }
  }
  *exclusive_out = 1;
  return STORE_OK;
}

/* ---- public API ------------------------------------------------------- */

int store_open(Store **out, const char *dir, int create) {
  Store *s;
  int dir_fd;
  int lock_fd;
  int log_fd = -1;
  struct stat st;

  if (out == NULL || dir == NULL || dir[0] == '\0') {
    return STORE_ERR_RANGE;
  }
  *out = NULL;

  dir_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir_fd < 0 && errno == ENOENT && create != 0) {
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
      return STORE_ERR_IO;
    }
    dir_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  }
  if (dir_fd < 0) {
    return errno == ENOENT ? STORE_ERR_NOENT : STORE_ERR_IO;
  }

  lock_fd = openat(dir_fd, "lock",
                   O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (lock_fd < 0) {
    close(dir_fd);
    return STORE_ERR_IO;
  }

  s = (Store *)calloc(1, sizeof(Store));
  if (s == NULL) {
    close(lock_fd);
    close(dir_fd);
    return STORE_ERR_NOMEM;
  }
  s->dir_fd = dir_fd;
  s->lock_fd = lock_fd;
  s->log_fd = -1;
  s->budget = 0u;
  s->dirty = 1;
  if (pthread_mutex_init(&s->mu, NULL) != 0) {
    free(s);
    close(lock_fd);
    close(dir_fd);
    return STORE_ERR_IO;
  }

  if (lock_acquire(s) < 0) {
    pthread_mutex_destroy(&s->mu);
    free(s);
    close(lock_fd);
    close(dir_fd);
    return STORE_ERR_IO;
  }
  cleanup_stale_temps(s);

  log_fd = openat(dir_fd, "store.log", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
  if (log_fd < 0 && errno == ENOENT) {
    if (create == 0) {
      lock_release(s);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return STORE_ERR_NOENT;
    }
    log_fd = openat(dir_fd, "store.log",
                    O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (log_fd < 0) {
      lock_release(s);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return STORE_ERR_IO;
    }
    {
      uint8_t hdr[LOG_HDR_SIZE];
      encode_log_header(hdr);
      if (write_at_full(log_fd, 0, hdr, LOG_HDR_SIZE) != 0 ||
          fsync(log_fd) != 0) {
        close(log_fd);
        lock_release(s);
        pthread_mutex_destroy(&s->mu);
        free(s);
        close(lock_fd);
        close(dir_fd);
        return STORE_ERR_IO;
      }
      sync_dir_fd(dir_fd);
    }
  }
  if (log_fd < 0) {
    lock_release(s);
    pthread_mutex_destroy(&s->mu);
    free(s);
    close(lock_fd);
    close(dir_fd);
    return STORE_ERR_IO;
  }
  if (fstat(log_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    close(log_fd);
    lock_release(s);
    pthread_mutex_destroy(&s->mu);
    free(s);
    close(lock_fd);
    close(dir_fd);
    return STORE_ERR_FORMAT;
  }
  if (st.st_size == 0) {
    if (create == 0) {
      close(log_fd);
      lock_release(s);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return STORE_ERR_FORMAT;
    }
    {
      uint8_t hdr[LOG_HDR_SIZE];
      encode_log_header(hdr);
      if (write_at_full(log_fd, 0, hdr, LOG_HDR_SIZE) != 0 ||
          fsync(log_fd) != 0) {
        close(log_fd);
        lock_release(s);
        pthread_mutex_destroy(&s->mu);
        free(s);
        close(lock_fd);
        close(dir_fd);
        return STORE_ERR_IO;
      }
    }
    if (fstat(log_fd, &st) != 0) {
      close(log_fd);
      lock_release(s);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return STORE_ERR_IO;
    }
  }
  s->log_fd = log_fd;
  s->log_dev = st.st_dev;
  s->log_ino = st.st_ino;
  s->have_ident = 1;
  {
    int r = load_from_file(s, (uint64_t)st.st_size);
    lock_release(s);
    if (r < 0) {
      state_clear(s);
      close(log_fd);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return r;
    }
  }
  {
    size_t dlen = strlen(dir);
    s->root_path = (char *)malloc(dlen + 1u);
    if (s->root_path == NULL) {
      state_clear(s);
      close(log_fd);
      lock_release(s);
      pthread_mutex_destroy(&s->mu);
      free(s);
      close(lock_fd);
      close(dir_fd);
      return STORE_ERR_NOMEM;
    }
    memcpy(s->root_path, dir, dlen + 1u);
  }
  *out = s;
  return STORE_OK;
}

void store_close(Store *s) {
  if (s == NULL) {
    return;
  }
  pthread_mutex_lock(&s->mu);
  if (lock_acquire(s) == STORE_OK) {
    if (refresh_locked(s) == STORE_OK && s->dirty != 0) {
      (void)write_index_locked(s);
    }
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  state_clear(s);
  if (s->log_fd >= 0) {
    close(s->log_fd);
  }
  close(s->lock_fd);
  close(s->dir_fd);
  pthread_mutex_destroy(&s->mu);
  free(s->root_path);
  free(s);
}

const char *store_root(const Store *s) {
  return s != NULL ? s->root_path : NULL;
}

int store_put(Store *s, uint32_t kind, const void *payload, size_t len,
              uint64_t *key_out) {
  uint8_t digest[32];
  uint64_t key;
  int r;
  int locked = 0;
  int file_locked = 0;

  if (s == NULL || (payload == NULL && len > 0u)) {
    return STORE_ERR_RANGE;
  }
  if ((uint64_t)len > STORE_MAX_PAYLOAD) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  locked = 1;
  r = lock_acquire(s);
  if (r < 0) {
    goto done;
  }
  file_locked = 1;
  r = refresh_locked(s);
  if (r < 0) {
    goto done;
  }
  sha256_buf(payload != NULL ? payload : (const void *)"", len, digest);
  key = get_le64(digest);

  {
    size_t idx = 0;
    if (map_find(s, key, &idx)) {
      Entry *e = &s->entries[idx];
      if (memcmp(e->digest, digest, 32) != 0) {
        r = STORE_ERR_COLLISION;
        goto done;
      }
      e->last_use = ++s->last_use;
      if (key_out != NULL) {
        *key_out = key;
      }
      r = STORE_OK;
      goto done;
    }
  }
  if (s->budget != 0u && (uint64_t)len > s->budget) {
    r = STORE_ERR_BUDGET;
    goto done;
  }
  {
    uint64_t off = 0;
    r = append_record(s, REC_FLAG_DATA, kind, key,
                      payload != NULL ? payload : (const void *)"",
                      (uint64_t)len, digest, &off);
    if (r < 0) {
      goto done;
    }
    r = state_put_entry(s, key, kind, off, (uint64_t)len, digest, 0);
    if (r < 0) {
      goto done;
    }
    s->dirty = 1;
    r = enforce_budget(s, key);
    if (r < 0) {
      goto done;
    }
  }
  if (key_out != NULL) {
    *key_out = key;
  }
  r = STORE_OK;

done:
  if (file_locked != 0) {
    lock_release(s);
  }
  if (locked != 0) {
    pthread_mutex_unlock(&s->mu);
  }
  return r;
}

int store_get(Store *s, uint64_t key, uint32_t *kind_out, void **payload_out,
              size_t *len_out) {
  int r;
  int file_locked = 0;
  uint8_t hdr[REC_HDR_SIZE];
  RecHeader rh;
  Entry *e;
  size_t idx = 0;
  uint8_t *buf = NULL;
  uint8_t digest[32];
  uint64_t len;

  if (payload_out != NULL) {
    *payload_out = NULL;
  }
  if (len_out != NULL) {
    *len_out = 0;
  }
  if (s == NULL) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  {
    int read_excl = 0;
    r = prepare_read_locked(s, &read_excl);
  }
  if (r < 0) {
    goto done;
  }
  file_locked = 1;
  if (!map_find(s, key, &idx)) {
    r = 0;
    goto done;
  }
  e = &s->entries[idx];
  if (e->live == 0u) {
    r = 0;
    goto done;
  }
  len = e->len;
  if (len > STORE_MAX_PAYLOAD) {
    r = STORE_ERR_CORRUPT;
    goto done;
  }
  if (read_at_full(s->log_fd, e->offset, hdr, REC_HDR_SIZE) != 0) {
    r = STORE_ERR_CORRUPT;
    goto done;
  }
  if (decode_rec_header(hdr, &rh) != STORE_OK ||
      rh.flags != REC_FLAG_DATA || rh.key != key || rh.kind != e->kind ||
      rh.len != len || memcmp(rh.digest, e->digest, 32) != 0) {
    r = STORE_ERR_CORRUPT;
    goto done;
  }
  buf = (uint8_t *)malloc(len > 0u ? (size_t)len : 1u);
  if (buf == NULL) {
    r = STORE_ERR_NOMEM;
    goto done;
  }
  if (len > 0u) {
    if (read_at_full(s->log_fd, e->offset + REC_HDR_SIZE, buf,
                     (size_t)len) != 0) {
      r = STORE_ERR_CORRUPT;
      goto done;
    }
  }
  sha256_buf(buf, (size_t)len, digest);
  if (memcmp(digest, e->digest, 32) != 0) {
    r = STORE_ERR_CORRUPT;
    goto done;
  }
  e->last_use = ++s->last_use;
  if (kind_out != NULL) {
    *kind_out = e->kind;
  }
  if (payload_out != NULL) {
    *payload_out = buf;
    buf = NULL;
  }
  if (len_out != NULL) {
    *len_out = (size_t)len;
  }
  r = 1;

done:
  free(buf);
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}

int store_has(Store *s, uint64_t key) {
  int r;
  int file_locked = 0;
  size_t idx = 0;

  if (s == NULL) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  {
    int read_excl = 0;
    r = prepare_read_locked(s, &read_excl);
  }
  if (r < 0) {
    goto done;
  }
  file_locked = 1;
  r = map_find(s, key, &idx) ? 1 : 0;
done:
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}

int store_remove(Store *s, uint64_t key) {
  int r;
  int file_locked = 0;
  size_t idx = 0;

  if (s == NULL) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  r = lock_acquire(s);
  if (r < 0) {
    goto done;
  }
  file_locked = 1;
  r = refresh_locked(s);
  if (r < 0) {
    goto done;
  }
  if (!map_find(s, key, &idx)) {
    r = 0;
    goto done;
  }
  r = append_tombstone(s, key);
  if (r < 0) {
    goto done;
  }
  state_remove_key(s, key);
  s->dirty = 1;
  r = 1;
done:
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}

int store_compact(Store *s) {
  int r;
  int file_locked = 0;

  if (s == NULL) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  r = lock_acquire(s);
  if (r < 0) {
    goto done;
  }
  file_locked = 1;
  r = compact_locked(s);
done:
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}

uint64_t store_bytes(Store *s) {
  int file_locked = 0;
  if (s == NULL) {
    return 0;
  }
  pthread_mutex_lock(&s->mu);
  {
    int read_excl = 0;
    if (prepare_read_locked(s, &read_excl) == STORE_OK) {
      file_locked = 1;
    }
  }
  {
    uint64_t v = s->live_bytes;
    if (file_locked != 0) {
      lock_release(s);
    }
    pthread_mutex_unlock(&s->mu);
    return v;
  }
}

int store_get_stats(Store *s, StoreStats *out) {
  int r;
  int file_locked = 0;
  struct stat st;
  if (s == NULL || out == NULL) {
    return STORE_ERR_RANGE;
  }
  memset(out, 0, sizeof(*out));
  pthread_mutex_lock(&s->mu);
  {
    int read_excl = 0;
    r = prepare_read_locked(s, &read_excl);
  }
  if (r < 0) {
    pthread_mutex_unlock(&s->mu);
    return r;
  }
  file_locked = 1;
  out->live_entries = (uint64_t)s->live_count;
  out->live_bytes = s->live_bytes;
  if (fstat(s->log_fd, &st) == 0 && st.st_size >= 0) {
    out->log_bytes = (uint64_t)st.st_size;
  } else {
    r = STORE_ERR_IO;
  }
  if (r == STORE_OK &&
      fstatat(s->dir_fd, "store.idx", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
      S_ISREG(st.st_mode) && st.st_size >= 0) {
    out->index_bytes = (uint64_t)st.st_size;
  }
  out->evictions = s->stat_evictions;
  out->compactions = s->stat_compactions;
  out->truncated_bytes = s->stat_truncated_bytes;
  out->corrupt_records = s->stat_corrupt_records;
  out->index_loads = s->stat_index_loads;
  out->index_rebuilds = s->stat_index_rebuilds;
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}

int store_set_budget(Store *s, uint64_t max_bytes) {
  int r;
  int file_locked = 0;

  if (s == NULL) {
    return STORE_ERR_RANGE;
  }
  pthread_mutex_lock(&s->mu);
  s->budget = max_bytes;
  r = lock_acquire(s);
  if (r < 0) {
    pthread_mutex_unlock(&s->mu);
    return r;
  }
  file_locked = 1;
  r = refresh_locked(s);
  if (r == STORE_OK) {
    r = enforce_budget(s, UINT64_MAX);
  }
  if (file_locked != 0) {
    lock_release(s);
  }
  pthread_mutex_unlock(&s->mu);
  return r;
}


/* ---- environment budget parsing -------------------------------------- */

static int store_parse_u64_decimal(const char *s, uint64_t *out) {
  uint64_t v = 0;
  if (s == NULL || s[0] == '\0') {
    return -1;
  }
  for (const char *p = s; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return -1;
    }
    unsigned d = (unsigned)(*p - '0');
    if (v > (UINT64_MAX - d) / 10u) {
      return -1;
    }
    v = v * 10u + d;
  }
  *out = v;
  return 0;
}

static int store_parse_gb_budget(const char *s, uint64_t *out) {
  const uint64_t gb = 1024ULL * 1024ULL * 1024ULL;
  uint64_t whole = 0;
  uint64_t frac = 0;
  uint64_t scale = 1;
  int frac_digits = 0;
  int seen_dot = 0;
  int any_digit = 0;
  if (s == NULL || s[0] == '\0') {
    return -1;
  }
  for (const char *p = s; *p != '\0'; p++) {
    if (*p == '.') {
      if (seen_dot) {
        return -1;
      }
      seen_dot = 1;
      continue;
    }
    if (*p < '0' || *p > '9') {
      return -1;
    }
    any_digit = 1;
    unsigned d = (unsigned)(*p - '0');
    if (!seen_dot) {
      if (whole > (UINT64_MAX / gb - d) / 10u) {
        return -1;
      }
      whole = whole * 10u + d;
    } else {
      if (frac_digits >= 9) {
        return -1;
      }
      frac = frac * 10u + d;
      scale *= 10u;
      frac_digits++;
    }
  }
  if (!any_digit) {
    return -1;
  }
  if (whole > UINT64_MAX / gb) {
    return -1;
  }
  uint64_t bytes = whole * gb;
  uint64_t add = (frac / scale) * gb;
  uint64_t rem = frac % scale;
  if (rem > 0u) {
    add += (rem * gb) / scale;
  }
  if (bytes > UINT64_MAX - add) {
    return -1;
  }
  *out = bytes + add;
  return 0;
}

int store_env_budget(uint64_t *out, int *specified, char *err, size_t errsz) {
  if (out != NULL) {
    *out = 0;
  }
  if (specified != NULL) {
    *specified = 0;
  }
  if (err != NULL && errsz > 0) {
    err[0] = '\0';
  }
  const char *bytes_env = getenv("LANG_CACHE_MAX_BYTES");
  const char *gb_env = getenv("LANG_CACHE_MAX_GB");
  if (bytes_env != NULL && bytes_env[0] != '\0') {
    uint64_t v = 0;
    if (store_parse_u64_decimal(bytes_env, &v) != 0) {
      if (err != NULL && errsz > 0) {
        (void)snprintf(err, errsz,
                       "invalid LANG_CACHE_MAX_BYTES/LANG_CACHE_MAX_GB value");
      }
      return -1;
    }
    if (out != NULL) {
      *out = v;
    }
    if (specified != NULL) {
      *specified = 1;
    }
    return 0;
  }
  if (gb_env != NULL && gb_env[0] != '\0') {
    uint64_t v = 0;
    if (store_parse_gb_budget(gb_env, &v) != 0) {
      if (err != NULL && errsz > 0) {
        (void)snprintf(err, errsz,
                       "invalid LANG_CACHE_MAX_BYTES/LANG_CACHE_MAX_GB value");
      }
      return -1;
    }
    if (out != NULL) {
      *out = v;
    }
    if (specified != NULL) {
      *specified = 1;
    }
    return 0;
  }
  return 0;
}
