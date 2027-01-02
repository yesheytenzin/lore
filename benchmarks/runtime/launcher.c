#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Run CMD [ARGS...] with stdout redirected to STDOUT_PATH and stderr to
 * /dev/null. Wait with wait4 so peak RSS is measured by the kernel, then
 * print one whitespace-separated key=value metrics line. The launcher is a
 * tiny forked parent so the child's ru_maxrss is not polluted by a large
 * interpreter's pre-exec resident set (posix_spawn/vfork on glibc can charge
 * the parent's RSS to the child until exec). */

static long long monotonic_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int sleep_us(long us) {
  struct timespec ts;
  ts.tv_sec = us / 1000000L;
  ts.tv_nsec = (us % 1000000L) * 1000L;
  return nanosleep(&ts, NULL);
}

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: launcher TIMEOUT_MS STDOUT_PATH CMD [ARGS...]\n");
    return 2;
  }
  char *end = NULL;
  errno = 0;
  long long timeout_ms = strtoll(argv[1], &end, 10);
  if (errno != 0 || end == argv[1] || *end != '\0' || timeout_ms < 0) {
    fprintf(stderr, "launcher: invalid timeout\n");
    return 2;
  }
  const char *stdout_path = argv[2];
  char **cmd = &argv[3];
  int out_fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (out_fd < 0) {
    fprintf(stderr, "launcher: cannot open stdout path: %s\n", strerror(errno));
    return 2;
  }
  int null_fd = open("/dev/null", O_WRONLY);
  if (null_fd < 0) {
    fprintf(stderr, "launcher: cannot open /dev/null: %s\n", strerror(errno));
    close(out_fd);
    return 2;
  }
  long long start = monotonic_ns();
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "launcher: fork failed: %s\n", strerror(errno));
    close(out_fd);
    close(null_fd);
    return 2;
  }
  if (pid == 0) {
    (void)setsid();
    if (dup2(out_fd, STDOUT_FILENO) < 0 ||
        dup2(null_fd, STDERR_FILENO) < 0) {
      _exit(127);
    }
    close(out_fd);
    close(null_fd);
    execv(cmd[0], cmd);
    _exit(127);
  }
  close(out_fd);
  close(null_fd);
  unsigned long long deadline_ns = 0;
  if (timeout_ms > 0) {
    deadline_ns = (unsigned long long)start
                  + (unsigned long long)timeout_ms * 1000000ULL;
  }
  int status = 0;
  struct rusage ru;
  memset(&ru, 0, sizeof ru);
  int timed_out = 0;
  for (;;) {
    pid_t done = wait4(pid, &status, WNOHANG, &ru);
    if (done == pid) break;
    if (done < 0 && errno != EINTR) {
      fprintf(stderr, "launcher: wait4 failed: %s\n", strerror(errno));
      return 2;
    }
    if (deadline_ns != 0
        && (unsigned long long)monotonic_ns() > deadline_ns) {
      timed_out = 1;
      (void)kill(-pid, SIGKILL);
      (void)kill(pid, SIGKILL);
      memset(&ru, 0, sizeof ru);
      while (wait4(pid, &status, 0, &ru) < 0 && errno == EINTR) {
      }
      break;
    }
    (void)sleep_us(50);
  }
  long long wall_ns = monotonic_ns() - start;
  int exit_code;
  if (timed_out) {
    exit_code = -9;
  } else if (WIFEXITED(status)) {
    exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    exit_code = -WTERMSIG(status);
  } else {
    exit_code = -1;
  }
  double user_ms = (double)ru.ru_utime.tv_sec * 1000.0
                   + (double)ru.ru_utime.tv_usec / 1000.0;
  double sys_ms = (double)ru.ru_stime.tv_sec * 1000.0
                  + (double)ru.ru_stime.tv_usec / 1000.0;
  printf("wall_ns=%lld user_ms=%.3f sys_ms=%.3f maxrss_kb=%ld exit=%d timed_out=%d\n",
         wall_ns, user_ms, sys_ms, ru.ru_maxrss, exit_code, timed_out);
  if (fflush(stdout) != 0) return 2;
  return 0;
}
