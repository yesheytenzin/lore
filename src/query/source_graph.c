#define _POSIX_C_SOURCE 200809L

#include "source_graph.h"
#include "qe.h"
#include "../frontend/lexer.h"
#include "../frontend/loader.h"
#include "../store/sha256.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SGRAPH_KIND 3u
#define SGRAPH_VERSION 1u
#define SGRAPH_STORE_KIND 17u

typedef struct SGraphPayload {
  unsigned char sha[32];
  char *data;
  size_t len;
} SGraphPayload;

typedef struct SGraphPath {
  char *path;
  QeKey key;
  uint32_t tag;
} SGraphPath;

struct LangSourceGraph {
  pthread_mutex_t mu;
  Qe *qe;
  Store *store;
  int owns_store;
  char *ns;
  SGraphPath *paths;
  size_t n_paths;
  size_t cap_paths;
  SGraphPayload *payloads;
  size_t n_payloads;
  size_t cap_payloads;
  LangSourceGraphStats stats;
  int persist_attached;
};

static uint64_t sg_load_le64(const unsigned char *b) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8u; i++) {
    v |= ((uint64_t)b[i]) << (i * 8u);
  }
  return v;
}

static char *sg_strdup(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *out = (char *)malloc(n + 1u);
  if (out != NULL) {
    memcpy(out, s, n + 1u);
  }
  return out;
}

static char *sg_canonical(const char *path) {
  char *rp = realpath(path, NULL);
  if (rp != NULL) {
    return rp;
  }
  return sg_strdup(path);
}

int lang_sgraph_read_direct(const char *path, char **out, size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fclose(f);
    errno = saved;
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    int saved = errno != 0 ? errno : EIO;
    fclose(f);
    errno = saved;
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fclose(f);
    errno = saved;
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    errno = ENOMEM;
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  if (got != len || ferror(f)) {
    int saved = errno != 0 ? errno : EIO;
    free(buf);
    fclose(f);
    errno = saved;
    return -1;
  }
  if (fclose(f) != 0) {
    int saved = errno != 0 ? errno : EIO;
    free(buf);
    errno = saved;
    return -1;
  }
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

static int sg_payload_find_prefix(const LangSourceGraph *g,
                                  uint64_t prefix) {
  for (size_t i = 0; i < g->n_payloads; i++) {
    if (sg_load_le64(g->payloads[i].sha) == prefix) {
      return (int)i;
    }
  }
  return -1;
}

static int sg_payload_add(LangSourceGraph *g, const unsigned char sha[32],
                          const char *data, size_t len) {
  int existing = sg_payload_find_prefix(g, sg_load_le64(sha));
  if (existing >= 0 && memcmp(g->payloads[existing].sha, sha, 32u) == 0) {
    return existing;
  }
  if (g->n_payloads == g->cap_payloads) {
    size_t nc = g->cap_payloads == 0 ? 16u : g->cap_payloads * 2u;
    if (nc > SIZE_MAX / sizeof(SGraphPayload)) {
      return -1;
    }
    SGraphPayload *grown =
        (SGraphPayload *)realloc(g->payloads, nc * sizeof(SGraphPayload));
    if (grown == NULL) {
      return -1;
    }
    g->payloads = grown;
    g->cap_payloads = nc;
  }
  char *copy = (char *)malloc(len + 1u);
  if (copy == NULL) {
    return -1;
  }
  if (len > 0) {
    memcpy(copy, data, len);
  }
  copy[len] = '\0';
  SGraphPayload *p = &g->payloads[g->n_payloads];
  memcpy(p->sha, sha, 32u);
  p->data = copy;
  p->len = len;
  return (int)g->n_payloads++;
}

static SGraphPath *sg_path_ensure(LangSourceGraph *g, const char *canon) {
  for (size_t i = 0; i < g->n_paths; i++) {
    if (strcmp(g->paths[i].path, canon) == 0) {
      return &g->paths[i];
    }
  }
  if (g->n_paths == g->cap_paths) {
    size_t nc = g->cap_paths == 0 ? 16u : g->cap_paths * 2u;
    if (nc > SIZE_MAX / sizeof(SGraphPath)) {
      return NULL;
    }
    SGraphPath *grown =
        (SGraphPath *)realloc(g->paths, nc * sizeof(SGraphPath));
    if (grown == NULL) {
      return NULL;
    }
    g->paths = grown;
    g->cap_paths = nc;
  }
  char *copy = sg_strdup(canon);
  if (copy == NULL) {
    return NULL;
  }
  unsigned char digest[32];
  sha256_buf(canon, strlen(canon), digest);
  uint64_t key = sg_load_le64(digest);
  uint32_t tag = (uint32_t)(qe_mix(key) & 0x7fffffffu);
  if (tag == 0u) {
    tag = 1u;
  }
  SGraphPath *p = &g->paths[g->n_paths++];
  p->path = copy;
  p->key = key;
  p->tag = tag;
  return p;
}

typedef struct SGraphQueryArgs {
  LangSourceGraph *g;
  const char *path;
  uint32_t tag;
  int err;
} SGraphQueryArgs;

static uint64_t sg_query_fn(Qe *q, void *ud) {
  SGraphQueryArgs *a = (SGraphQueryArgs *)ud;
  (void)qe_input(q, a->tag);
  char *buf = NULL;
  size_t len = 0;
  int rr = lang_sgraph_read_direct(a->path, &buf, &len);
  if (rr != 0) {
    a->err = rr;
    qe_fail_current(q);
    return 0;
  }
  a->g->stats.disk_reads++;
  unsigned char sha[32];
  sha256_buf(buf, len, sha);
  uint64_t hash = sg_load_le64(sha);
  if (sg_payload_add(a->g, sha, buf, len) < 0) {
    free(buf);
    a->err = -1;
    errno = ENOMEM;
    qe_fail_current(q);
    return 0;
  }
  if (a->g->store != NULL) {
    uint64_t skey = 0;
    int pr = store_put(a->g->store, SGRAPH_STORE_KIND, buf, len, &skey);
    if (pr != STORE_OK) {
      /* Store failures (for example a tight budget) never fail the read. */
      a->g->stats.persist_write_errors++;
    }
  }
  free(buf);
  a->err = 0;
  return hash;
}

static uint64_t sg_input_version(const char *canon, const struct stat *st) {
  char buf[256];
  int n = snprintf(buf, sizeof(buf),
                   "SGSRC-v1\n%s\n%llu|%llu|%llu|%llu|%lld|%ld|%lld|%ld",
                   canon, (unsigned long long)st->st_dev,
                   (unsigned long long)st->st_ino,
                   (unsigned long long)st->st_mode,
                   (unsigned long long)st->st_size,
                   (long long)st->st_mtim.tv_sec,
                   (long)st->st_mtim.tv_nsec,
                   (long long)st->st_ctim.tv_sec,
                   (long)st->st_ctim.tv_nsec);
  if (n <= 0 || (size_t)n >= sizeof(buf)) {
    return 0;
  }
  unsigned char digest[32];
  sha256_buf(buf, (size_t)n, digest);
  return sg_load_le64(digest);
}

LangSourceGraph *lang_sgraph_new_borrowed(Store *store,
                                          const char *namespace_id) {
  LangSourceGraph *g = (LangSourceGraph *)calloc(1, sizeof(*g));
  if (g == NULL) {
    return NULL;
  }
  if (pthread_mutex_init(&g->mu, NULL) != 0) {
    free(g);
    return NULL;
  }
  g->qe = qe_new();
  if (g->qe == NULL) {
    pthread_mutex_destroy(&g->mu);
    free(g);
    return NULL;
  }
  g->ns = sg_strdup(namespace_id != NULL && namespace_id[0] != '\0'
                        ? namespace_id
                        : "source-v1");
  if (g->ns == NULL) {
    qe_free(g->qe);
    pthread_mutex_destroy(&g->mu);
    free(g);
    return NULL;
  }
  g->store = store;
  g->owns_store = 0;
  if (store != NULL) {
    if (qe_persist_attach(g->qe, store, g->ns) != 0) {
      qe_free(g->qe);
      free(g->ns);
      pthread_mutex_destroy(&g->mu);
      free(g);
      return NULL;
    }
    g->persist_attached = 1;
    QePersistStats ps;
    memset(&ps, 0, sizeof(ps));
    if (qe_persist_load(g->qe, &ps) == 0) {
      g->stats.persist_nodes_loaded = ps.nodes_loaded;
      g->stats.persist_records_stale = ps.records_stale;
      g->stats.persist_corrupt_records = ps.corrupt_records;
      g->stats.persist_corrupt_index = ps.corrupt_index;
    } else {
      g->stats.persist_corrupt_index++;
    }
  }
  return g;
}

LangSourceGraph *lang_sgraph_new(const char *store_dir,
                                 const char *namespace_id) {
  Store *st = NULL;
  int owns = 0;
  if (store_dir != NULL && store_dir[0] != '\0') {
    if (store_open(&st, store_dir, 1) == STORE_OK && st != NULL) {
      owns = 1;
    } else {
      st = NULL;
    }
  }
  LangSourceGraph *g = lang_sgraph_new_borrowed(st, namespace_id);
  if (g == NULL) {
    if (st != NULL) {
      store_close(st);
    }
    return NULL;
  }
  g->owns_store = owns;
  if (st != NULL) {
    uint64_t budget = 0;
    int specified = 0;
    char err[128];
    if (store_env_budget(&budget, &specified, err, sizeof(err)) == 0 &&
        specified != 0) {
      if (store_set_budget(st, budget) != STORE_OK) {
        g->stats.persist_write_errors++;
      }
    } else {
      g->stats.persist_write_errors++;
    }
  }
  return g;
}

int lang_sgraph_set_budget(LangSourceGraph *g, uint64_t max_bytes) {
  if (g == NULL || g->store == NULL) {
    return -1;
  }
  return store_set_budget(g->store, max_bytes) == STORE_OK ? 0 : -1;
}

void lang_sgraph_free(LangSourceGraph *g) {
  if (g == NULL) {
    return;
  }
  if (g->persist_attached) {
    QePersistStats ps;
    memset(&ps, 0, sizeof(ps));
    if (qe_persist_save(g->qe, &ps) == 0) {
      g->stats.persist_records_stale += ps.records_stale;
      g->stats.persist_corrupt_records += ps.corrupt_records;
      g->stats.persist_corrupt_index += ps.corrupt_index;
      g->stats.persist_write_errors += ps.write_errors;
    } else {
      g->stats.persist_write_errors++;
    }
    qe_persist_detach(g->qe);
  }
  qe_free(g->qe);
  if (g->owns_store && g->store != NULL) {
    store_close(g->store);
  }
  for (size_t i = 0; i < g->n_paths; i++) {
    free(g->paths[i].path);
  }
  free(g->paths);
  for (size_t i = 0; i < g->n_payloads; i++) {
    free(g->payloads[i].data);
  }
  free(g->payloads);
  free(g->ns);
  pthread_mutex_destroy(&g->mu);
  free(g);
}

void lang_sgraph_stats(const LangSourceGraph *g, LangSourceGraphStats *out) {
  if (out == NULL) {
    return;
  }
  memset(out, 0, sizeof(*out));
  if (g == NULL) {
    return;
  }
  *out = g->stats;
}

static SGraphPayload *sg_fetch_store_payload(LangSourceGraph *g,
                                             uint64_t hash) {
  if (g->store == NULL) {
    return NULL;
  }
  uint32_t rkind = 0;
  void *data = NULL;
  size_t len = 0;
  int gr = store_get(g->store, hash, &rkind, &data, &len);
  if (gr == 1 && rkind == SGRAPH_STORE_KIND && data != NULL) {
    unsigned char sha[32];
    sha256_buf((const char *)data, len, sha);
    if (sg_load_le64(sha) == hash) {
      int idx = sg_payload_add(g, sha, (const char *)data, len);
      free(data);
      if (idx < 0) {
        return NULL;
      }
      g->stats.store_hits++;
      return &g->payloads[idx];
    }
    g->stats.corrupt_recovered++;
  } else if (gr == 0) {
    g->stats.store_misses++;
  } else {
    g->stats.corrupt_recovered++;
  }
  free(data);
  return NULL;
}

static uint64_t sg_run_query(LangSourceGraph *g, SGraphPath *node,
                             const char *canon, int *out_err) {
  SGraphQueryArgs args;
  memset(&args, 0, sizeof(args));
  args.g = g;
  args.path = canon;
  args.tag = node->tag;
  QeStats before = qe_stats(g->qe);
  uint64_t hash = qe_get_meta(g->qe, node->key, SGRAPH_KIND, SGRAPH_VERSION,
                              sg_query_fn, &args);
  QeStats after = qe_stats(g->qe);
  if (after.recomputed > before.recomputed) {
    g->stats.query_recomputed++;
  } else if (hash != 0) {
    g->stats.query_hits++;
  }
  if (out_err != NULL) {
    *out_err = args.err;
  }
  return hash;
}

int lang_sgraph_read(LangSourceGraph *g, const char *path, char **out,
                     size_t *out_len) {
  if (out != NULL) {
    *out = NULL;
  }
  if (out_len != NULL) {
    *out_len = 0;
  }
  if (g == NULL || path == NULL || out == NULL || out_len == NULL) {
    errno = EINVAL;
    return -1;
  }
  char *canon = sg_canonical(path);
  if (canon == NULL) {
    errno = ENOMEM;
    return -1;
  }
  pthread_mutex_lock(&g->mu);
  struct stat st;
  if (stat(canon, &st) != 0) {
    int saved = errno != 0 ? errno : ENOENT;
    pthread_mutex_unlock(&g->mu);
    free(canon);
    errno = saved;
    return -1;
  }
  if (!S_ISREG(st.st_mode) || st.st_size < 0) {
    pthread_mutex_unlock(&g->mu);
    free(canon);
    errno = EINVAL;
    return -1;
  }
  if ((unsigned long long)st.st_size >
      (unsigned long long)LANG_MAX_FILE_SIZE) {
    pthread_mutex_unlock(&g->mu);
    free(canon);
    return -2;
  }
  SGraphPath *node = sg_path_ensure(g, canon);
  if (node == NULL) {
    pthread_mutex_unlock(&g->mu);
    free(canon);
    errno = ENOMEM;
    return -1;
  }
  uint64_t iv = sg_input_version(canon, &st);
  qe_set_input(g->qe, node->tag, iv);
  int qerr = 0;
  uint64_t hash = sg_run_query(g, node, canon, &qerr);
  if (hash == 0) {
    int rc = qerr != 0 ? qerr : -1;
    if (qerr == 0) {
      errno = EIO;
    }
    pthread_mutex_unlock(&g->mu);
    free(canon);
    return rc;
  }
  int pi = sg_payload_find_prefix(g, hash);
  SGraphPayload *payload = pi >= 0 ? &g->payloads[pi] : NULL;
  if (payload == NULL) {
    payload = sg_fetch_store_payload(g, hash);
  }
  if (payload == NULL) {
    /* Persisted node metadata hit but the store payload was evicted or
     * corrupt: invalidate and recompute once from disk. */
    g->stats.corrupt_recovered++;
    qe_invalidate(g->qe, node->key);
    qerr = 0;
    hash = sg_run_query(g, node, canon, &qerr);
    if (hash == 0) {
      int rc = qerr != 0 ? qerr : -1;
      if (qerr == 0) {
        errno = EIO;
      }
      pthread_mutex_unlock(&g->mu);
      free(canon);
      return rc;
    }
    pi = sg_payload_find_prefix(g, hash);
    if (pi < 0) {
      payload = sg_fetch_store_payload(g, hash);
    } else {
      payload = &g->payloads[pi];
    }
  }
  if (payload == NULL) {
    pthread_mutex_unlock(&g->mu);
    free(canon);
    errno = EIO;
    return -1;
  }
  char *copy = (char *)malloc(payload->len + 1u);
  if (copy == NULL) {
    pthread_mutex_unlock(&g->mu);
    free(canon);
    errno = ENOMEM;
    return -1;
  }
  if (payload->len > 0) {
    memcpy(copy, payload->data, payload->len);
  }
  copy[payload->len] = '\0';
  *out = copy;
  *out_len = payload->len;
  g->stats.bytes_served += payload->len;
  pthread_mutex_unlock(&g->mu);
  free(canon);
  return 0;
}

/* ---- active graph hook ------------------------------------------------ */

static _Thread_local LangSourceGraph *g_active_graph = NULL;
static int g_atexit_registered = 0;

static void sg_atexit(void) {
  if (g_active_graph != NULL) {
    LangSourceGraph *g = g_active_graph;
    g_active_graph = NULL;
    lang_loader_set_read_hook(NULL, NULL);
    lang_sgraph_free(g);
  }
}

static int sg_loader_read_hook(void *ud, const char *path, char **out,
                               size_t *out_len) {
  return lang_sgraph_read((LangSourceGraph *)ud, path, out, out_len);
}

void lang_sgraph_activate(LangSourceGraph *g) {
  if (g_active_graph == g) {
    return;
  }
  if (g_active_graph != NULL) {
    lang_sgraph_deactivate();
  }
  g_active_graph = g;
  if (g != NULL) {
    lang_loader_set_read_hook(sg_loader_read_hook, g);
    if (!g_atexit_registered) {
      atexit(sg_atexit);
      g_atexit_registered = 1;
    }
  } else {
    lang_loader_set_read_hook(NULL, NULL);
  }
}

void lang_sgraph_thread_bind(LangSourceGraph *g) {
  lang_loader_set_read_hook(g != NULL ? sg_loader_read_hook : NULL, g);
}

void lang_sgraph_thread_unbind(void) {
  lang_loader_set_read_hook(NULL, NULL);
}

void lang_sgraph_deactivate(void) {
  if (g_active_graph == NULL) {
    lang_loader_set_read_hook(NULL, NULL);
    return;
  }
  LangSourceGraph *g = g_active_graph;
  g_active_graph = NULL;
  lang_loader_set_read_hook(NULL, NULL);
  lang_sgraph_free(g);
}

LangSourceGraph *lang_sgraph_active(void) { return g_active_graph; }

int lang_sgraph_read_active(const char *path, char **out, size_t *out_len) {
  if (g_active_graph != NULL) {
    return lang_sgraph_read(g_active_graph, path, out, out_len);
  }
  return lang_sgraph_read_direct(path, out, out_len);
}
