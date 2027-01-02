#include "pkg/pkg_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define GIT_CMD_OUT_MAX 65536u

static int hex40_valid(const char *s) {
  if (s == NULL || strlen(s) != 40) {
    return 0;
  }
  for (size_t i = 0; i < 40; i++) {
    if (!isxdigit((unsigned char)s[i])) {
      return 0;
    }
  }
  return 1;
}

static void hex40_normalize(char *s) {
  for (size_t i = 0; s[i] != '\0'; i++) {
    s[i] = (char)tolower((unsigned char)s[i]);
  }
}

int pkg_git_is_local(const char *git, const char *base_dir, char *path_out,
                     size_t path_out_sz) {
  if (git == NULL || git[0] == '\0' || path_out == NULL || path_out_sz == 0) {
    return 0;
  }
  const char *p = NULL;
  if (strncmp(git, "file://", 7) == 0) {
    p = git + 7;
    if (strncmp(p, "localhost/", 10) == 0) {
      p += 9;
    }
    if (*p != '/') {
      return 0;
    }
  } else if (strstr(git, "://") != NULL) {
    return 0;
  } else {
    const char *colon = strchr(git, ':');
    const char *slash = strchr(git, '/');
    if (colon != NULL && (slash == NULL || colon < slash)) {
      return 0; /* scp-like remote host:path */
    }
    if (git[0] == '/') {
      p = git;
    }
  }
  if (p != NULL) {
    if (strlen(p) + 1 > path_out_sz) {
      return 0;
    }
    strcpy(path_out, p);
    return 1;
  }
  if (base_dir == NULL || base_dir[0] == '\0') {
    return 0;
  }
  return pkg_path_join(path_out, path_out_sz, base_dir, git);
}

static int remote_url_allowed(const char *url) {
  if (url == NULL || url[0] == '\0') {
    return 0;
  }
  static const char *const kAllowed[] = {"https://", "http://", "ssh://",
                                         "git://"};
  for (size_t i = 0; i < sizeof(kAllowed) / sizeof(kAllowed[0]); i++) {
    if (strncmp(url, kAllowed[i], strlen(kAllowed[i])) == 0) {
      return 1;
    }
  }
  /* scp-like user@host:path form; reject ext:: and other helpers. */
  const char *at = strchr(url, '@');
  const char *colon = strchr(url, ':');
  const char *slash = strchr(url, '/');
  if (at != NULL && at != url && colon != NULL && at < colon &&
      (slash == NULL || colon < slash)) {
    return 1;
  }
  return 0;
}

/* Run argv[0] with argv using fork/exec (never a shell). stdout and stderr
 * share one bounded capture buffer; returns the exit status (or -1). */
static int run_git(char *const argv[], char **out_text) {
  *out_text = NULL;
  int fds[2];
  if (pipe(fds) != 0) {
    return -1;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    return -1;
  }
  if (pid == 0) {
    close(fds[0]);
    if (dup2(fds[1], STDOUT_FILENO) < 0 ||
        dup2(fds[1], STDERR_FILENO) < 0) {
      _exit(126);
    }
    if (fds[1] != STDOUT_FILENO && fds[1] != STDERR_FILENO) {
      close(fds[1]);
    }
    (void)setenv("GIT_TERMINAL_PROMPT", "0", 1);
    (void)setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    (void)setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
    (void)setenv("GIT_ATTR_NOSYSTEM", "1", 1);
    (void)setenv("LC_ALL", "C", 1);
    execvp(argv[0], argv);
    _exit(127);
  }
  close(fds[1]);
  char *buf = (char *)malloc(GIT_CMD_OUT_MAX + 1);
  if (buf == NULL) {
    close(fds[0]);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    return -1;
  }
  size_t len = 0;
  for (;;) {
    char chunk[512];
    ssize_t r = read(fds[0], chunk, sizeof(chunk));
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (r == 0) {
      break;
    }
    size_t avail = GIT_CMD_OUT_MAX - len;
    size_t take = (size_t)r < avail ? (size_t)r : avail;
    if (take > 0) {
      memcpy(buf + len, chunk, take);
      len += take;
    }
  }
  close(fds[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      status = -1;
      break;
    }
  }
  buf[len] = '\0';
  *out_text = buf;
  if (status < 0) {
    return -1;
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return -1;
}

static void trim_ws(char *s) {
  size_t n = strlen(s);
  while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                   s[n - 1] == ' ' || s[n - 1] == '\t')) {
    s[--n] = '\0';
  }
  char *p = s;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    p++;
  }
  if (p != s) {
    memmove(s, p, strlen(p) + 1);
  }
}

static int git_error_text(const char *cmd_out, char *err, size_t err_sz,
                          const char *context) {
  char clean[256];
  size_t n = 0;
  if (cmd_out != NULL) {
    for (const char *p = cmd_out; *p != '\0' && n + 1 < sizeof(clean); p++) {
      char c = *p;
      if (c == '\n' || c == '\r' || c == '\t') {
        c = ' ';
      }
      clean[n++] = c;
    }
  }
  clean[n] = '\0';
  trim_ws(clean);
  if (clean[0] != '\0') {
    pkg_err_set(err, err_sz, "%s: %s", context, clean);
  } else {
    pkg_err_set(err, err_sz, "%s (git command failed)", context);
  }
  return 0;
}

void pkg_git_norm_ref(const char *ref_kind, const char *ref, char *out,
                      size_t out_sz) {
  if (ref_kind == NULL || ref_kind[0] == '\0' || ref == NULL ||
      ref[0] == '\0') {
    (void)snprintf(out, out_sz, "head");
    return;
  }
  (void)snprintf(out, out_sz, "%s:%s", ref_kind, ref);
}

static int resolve_local_commit(const char *repo, const char *ref_kind,
                                const char *ref, char commit[41], char *err,
                                size_t err_sz) {
  const char *cands[4];
  size_t n = 0;
  char c1[512];
  char c2[512];
  if (ref_kind == NULL || ref_kind[0] == '\0') {
    cands[n++] = "HEAD^{commit}";
  } else if (strcmp(ref_kind, "rev") == 0) {
    if (strlen(ref) + 10 >= sizeof(c1)) {
      pkg_err_set(err, err_sz, "git rev '%s' is too long", ref);
      return 0;
    }
    snprintf(c1, sizeof(c1), "%s^{commit}", ref);
    cands[n++] = c1;
  } else if (strcmp(ref_kind, "tag") == 0) {
    if (strlen(ref) + 20 >= sizeof(c1)) {
      pkg_err_set(err, err_sz, "git tag '%s' is too long", ref);
      return 0;
    }
    snprintf(c1, sizeof(c1), "refs/tags/%s^{commit}", ref);
    snprintf(c2, sizeof(c2), "refs/tags/%s", ref);
    cands[n++] = c1;
    cands[n++] = c2;
  } else if (strcmp(ref_kind, "branch") == 0) {
    if (strlen(ref) + 24 >= sizeof(c1)) {
      pkg_err_set(err, err_sz, "git branch '%s' is too long", ref);
      return 0;
    }
    snprintf(c1, sizeof(c1), "refs/heads/%s^{commit}", ref);
    snprintf(c2, sizeof(c2), "refs/remotes/origin/%s^{commit}", ref);
    cands[n++] = c1;
    cands[n++] = c2;
  } else {
    pkg_err_set(err, err_sz, "invalid git ref kind '%s'", ref_kind);
    return 0;
  }
  if (strlen(repo) >= PKG_PATH_MAX) {
    pkg_err_set(err, err_sz, "git repository path too long");
    return 0;
  }
  char repo_buf[PKG_PATH_MAX];
  strcpy(repo_buf, repo);
  for (size_t i = 0; i < n; i++) {
    char cand_buf[512];
    if (strlen(cands[i]) >= sizeof(cand_buf)) {
      continue;
    }
    strcpy(cand_buf, cands[i]);
    char *argv[8];
    argv[0] = "git";
    argv[1] = "-C";
    argv[2] = repo_buf;
    argv[3] = "rev-parse";
    argv[4] = "--verify";
    argv[5] = "--quiet";
    argv[6] = cand_buf;
    argv[7] = NULL;
    char *out = NULL;
    int st = run_git(argv, &out);
    if (st == 0 && out != NULL) {
      trim_ws(out);
      if (hex40_valid(out)) {
        strcpy(commit, out);
        hex40_normalize(commit);
        free(out);
        return 1;
      }
    }
    free(out);
  }
  pkg_err_set(err, err_sz,
              "git ref '%s' not found in repository '%s'",
              ref_kind == NULL ? "HEAD" : ref, repo);
  return 0;
}

static int resolve_remote_commit(const char *url, const char *ref_kind,
                                 const char *ref, char commit[41], char *err,
                                 size_t err_sz) {
  char pat1[300];
  char pat2[300];
  if (strlen(url) >= PKG_PATH_MAX) {
    pkg_err_set(err, err_sz, "git URL is too long");
    return 0;
  }
  char url_buf[PKG_PATH_MAX];
  strcpy(url_buf, url);
  char *argv[7];
  int argc = 0;
  argv[argc++] = "git";
  argv[argc++] = "ls-remote";
  argv[argc++] = "--exit-code";
  argv[argc++] = url_buf;
  if (ref_kind == NULL || ref_kind[0] == '\0') {
    argv[argc++] = "HEAD";
  } else if (strcmp(ref_kind, "branch") == 0) {
    (void)snprintf(pat1, sizeof(pat1), "refs/heads/%s", ref);
    argv[argc++] = pat1;
  } else if (strcmp(ref_kind, "tag") == 0) {
    (void)snprintf(pat1, sizeof(pat1), "refs/tags/%s", ref);
    (void)snprintf(pat2, sizeof(pat2), "refs/tags/%s^{}", ref);
    argv[argc++] = pat1;
    argv[argc++] = pat2;
  } else {
    pkg_err_set(err, err_sz,
                "git rev '%s' requires a local repository or full 40-hex "
                "commit", ref);
    return 0;
  }
  argv[argc] = NULL;
  char *out = NULL;
  int st = run_git(argv, &out);
  if (st != 0 || out == NULL) {
    int r = git_error_text(out, err, err_sz,
                           "cannot resolve git ref from remote URL");
    free(out);
    return r;
  }
  int found = 0;
  char first[41];
  first[0] = '\0';
  char *save = NULL;
  for (char *line = strtok_r(out, "\n", &save); line != NULL;
       line = strtok_r(NULL, "\n", &save)) {
    char *tab = strchr(line, '\t');
    if (tab == NULL) {
      continue;
    }
    *tab = '\0';
    const char *name = tab + 1;
    if (hex40_valid(line)) {
      char h[41];
      strcpy(h, line);
      hex40_normalize(h);
      if (strstr(name, "^{}") != NULL) {
        strcpy(commit, h);
        found = 1;
        break;
      }
      if (first[0] == '\0') {
        strcpy(first, h);
      }
    }
  }
  free(out);
  if (!found && first[0] != '\0') {
    strcpy(commit, first);
    found = 1;
  }
  if (!found) {
    pkg_err_set(err, err_sz, "git ref '%s' not found at '%s'",
                ref_kind == NULL ? "HEAD" : ref, url);
    return 0;
  }
  return 1;
}

int pkg_git_resolve_commit(const char *git, const char *base_dir,
                           const char *ref_kind, const char *ref,
                           int allow_network, char commit_out[41], char *err,
                           size_t err_sz) {
  if (git == NULL || git[0] == '\0') {
    pkg_err_set(err, err_sz, "missing git URL");
    return 0;
  }
  if (ref_kind == NULL && ref != NULL) {
    ref_kind = "rev";
  }
  if (ref_kind != NULL && ref == NULL) {
    pkg_err_set(err, err_sz, "git %s requires a value", ref_kind);
    return 0;
  }
  if (ref_kind != NULL && strcmp(ref_kind, "rev") == 0 && ref != NULL &&
      hex40_valid(ref)) {
    strcpy(commit_out, ref);
    hex40_normalize(commit_out);
    return 1;
  }
  char local[PKG_PATH_MAX];
  if (pkg_git_is_local(git, base_dir, local, sizeof(local))) {
    if (!pkg_dir_exists(local)) {
      pkg_err_set(err, err_sz,
                  "git repository '%s' does not exist", local);
      return 0;
    }
    return resolve_local_commit(local, ref_kind, ref, commit_out, err,
                                err_sz);
  }
  if (!allow_network) {
    pkg_err_set(err, err_sz,
                "remote git dependency '%s' requires explicit network fetch "
                "(use `lang pkg fetch` or `lang pkg update` with network, or "
                "vendor/cache the dependency)", git);
    return 0;
  }
  if (!remote_url_allowed(git)) {
    pkg_err_set(err, err_sz, "unsupported git URL scheme: '%s'", git);
    return 0;
  }
  return resolve_remote_commit(git, ref_kind, ref, commit_out, err, err_sz);
}

int pkg_git_checkout(const char *git, const char *base_dir,
                     const char *commit, int allow_network, char *tmp_out,
                     size_t tmp_out_sz, char *err, size_t err_sz) {
  if (commit == NULL || !hex40_valid(commit)) {
    pkg_err_set(err, err_sz, "invalid git commit '%s'",
                commit == NULL ? "(null)" : commit);
    return 0;
  }
  char source[PKG_PATH_MAX];
  int local = pkg_git_is_local(git, base_dir, source, sizeof(source));
  if (local) {
    if (!pkg_dir_exists(source)) {
      pkg_err_set(err, err_sz, "git repository '%s' does not exist", source);
      return 0;
    }
  } else {
    if (!allow_network) {
      pkg_err_set(err, err_sz,
                  "remote git dependency '%s' requires explicit network fetch",
                  git);
      return 0;
    }
    if (!remote_url_allowed(git)) {
      pkg_err_set(err, err_sz, "unsupported git URL scheme: '%s'", git);
      return 0;
    }
    if (strlen(git) >= sizeof(source)) {
      pkg_err_set(err, err_sz, "git URL is too long");
      return 0;
    }
    strcpy(source, git);
  }
  char tmpl[PKG_PATH_MAX];
  const char *tmpbase = getenv("TMPDIR");
  if (tmpbase == NULL || tmpbase[0] == '\0') {
    tmpbase = "/tmp";
  }
  if (snprintf(tmpl, sizeof(tmpl), "%s/lang-pkg-git-XXXXXX", tmpbase) < 0 ||
      strlen(tmpl) >= sizeof(tmpl)) {
    pkg_err_set(err, err_sz, "temporary path too long");
    return 0;
  }
  if (mkdtemp(tmpl) == NULL) {
    pkg_err_set(err, err_sz, "cannot create temporary checkout directory: %s",
                strerror(errno));
    return 0;
  }
  char *argv[15];
  argv[0] = "git";
  argv[1] = "-c";
  argv[2] = "core.autocrlf=false";
  argv[3] = "-c";
  argv[4] = "core.eol=lf";
  argv[5] = "-c";
  argv[6] = "protocol.ext.allow=never";
  argv[7] = "clone";
  argv[8] = "--quiet";
  argv[9] = "--no-checkout";
  argv[10] = "--no-hardlinks";
  argv[11] = "--";
  argv[12] = source;
  argv[13] = tmpl;
  argv[14] = NULL;
  char *out = NULL;
  int st = run_git(argv, &out);
  if (st != 0) {
    (void)git_error_text(out, err, err_sz, "git clone failed");
    free(out);
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  free(out);
  out = NULL;
  char commit_buf[41];
  strcpy(commit_buf, commit);
  char *argv_checkout[12];
  argv_checkout[0] = "git";
  argv_checkout[1] = "-c";
  argv_checkout[2] = "core.autocrlf=false";
  argv_checkout[3] = "-c";
  argv_checkout[4] = "core.eol=lf";
  argv_checkout[5] = "-C";
  argv_checkout[6] = tmpl;
  argv_checkout[7] = "checkout";
  argv_checkout[8] = "--quiet";
  argv_checkout[9] = "--detach";
  argv_checkout[10] = commit_buf;
  argv_checkout[11] = NULL;
  st = run_git(argv_checkout, &out);
  if (st != 0) {
    (void)git_error_text(out, err, err_sz, "git checkout failed");
    free(out);
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  free(out);
  char gitpath[PKG_PATH_MAX];
  char modpath[PKG_PATH_MAX];
  if (!pkg_path_join(gitpath, sizeof(gitpath), tmpl, ".git")) {
    pkg_err_set(err, err_sz, "checkout path too long");
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  if (!pkg_rm_rf(gitpath)) {
    pkg_err_set(err, err_sz, "cannot remove temporary .git directory");
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  if (pkg_path_join(modpath, sizeof(modpath), tmpl, ".gitmodules") &&
      pkg_file_exists(modpath)) {
    pkg_err_set(err, err_sz,
                "git submodules are not supported (found .gitmodules in "
                "commit %s)", commit);
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  if (strlen(tmpl) + 1 > tmp_out_sz) {
    pkg_err_set(err, err_sz, "checkout path too long");
    (void)pkg_rm_rf(tmpl);
    return 0;
  }
  strcpy(tmp_out, tmpl);
  return 1;
}
