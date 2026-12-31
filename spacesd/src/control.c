// control.c — see control.h.
#include "control.h"
#include "actions.h"
#include "model.h"
#include "state.h"
#include "yabai_ipc.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_REQUEST 4096
#define MAX_PENDING 8

struct request {
  int fd;
  uint64_t received_ms;
  bool expires;
  int argc;
  char* argv[16]; // into buf
  char buf[MAX_REQUEST + 1];
};

static dispatch_queue_t g_control_q;
static int g_pending; // requests handed to the main queue and not yet answered; only g_control_q touches it

static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / NSEC_PER_MSEC; }

static struct sockaddr_un control_addr(void) {
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  return addr;
}

static int control_connect(void) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_un addr = control_addr();
  if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0) return fd;
  close(fd);
  return -1;
}

bool control_daemon_running(void) {
  int fd = control_connect();
  if (fd >= 0) close(fd);
  return fd >= 0;
}

static void answer(struct request* r, const char* reply) {
  send(r->fd, reply, strlen(reply), 0);
  close(r->fd);
  free(r);
}

static void request_done(void* unused) { g_pending--; }

static void run_request(void* ctx) {
  static uint64_t last_start_ms, stall_start_ms, stall_end_ms;
  static char reply[8192];
  struct request* r = ctx;
  uint64_t now = now_ms();
  if (r->expires && request_is_stale(r->received_ms, last_start_ms, stall_start_ms, stall_end_ms, now)) {
    unsigned long long waited = now - r->received_ms;
    logln("control: dropped '%s', which waited %llu ms", r->argv[0], waited);
    snprintf(reply, sizeof(reply), "err: dropped, spacesd was busy (waited %llu ms)", waited);
  } else {
    if (r->expires) last_start_ms = now;
    handle_command(r->argc, r->argv, reply, sizeof(reply));
    uint64_t end = now_ms();
    if (end > now + STALE_MS) { stall_start_ms = now; stall_end_ms = end; }
  }
  dispatch_async_f(g_control_q, NULL, request_done); // first, so a client that has its answer no longer counts
  answer(r, reply);
}

static bool read_request(struct request* r) {
  struct timeval tv = {.tv_sec = 0, .tv_usec = 500000};
  setsockopt(r->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(r->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  int len = 0;
  if (recv(r->fd, &len, sizeof(int), MSG_WAITALL) != sizeof(int)
      || len <= 0 || len > MAX_REQUEST) return false;
  if (recv(r->fd, r->buf, (size_t)len, MSG_WAITALL) != len) return false;
  r->buf[len] = '\0';
  r->argc = yabai_unframe(r->buf, len, r->argv, 16);
  r->expires = r->argc > 0 && command_expires(r->argv[0]);
  return true;
}

static void accept_request(int lfd) {
  int fd = accept(lfd, NULL, NULL);
  if (fd < 0) return;
  struct request* r = calloc(1, sizeof(*r));
  if (!r) { close(fd); return; }
  r->fd = fd;
  r->received_ms = now_ms();
  if (!read_request(r)) {
    close(fd);
    free(r);
  } else if (r->expires && g_pending >= MAX_PENDING) {
    answer(r, "err: dropped, too many commands are waiting");
  } else {
    g_pending++;
    dispatch_async_f(dispatch_get_main_queue(), r, run_request);
  }
}

void control_server_start(void) {
  unlink(g_sock_path);
  int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (lfd < 0) {
    logln("control: socket failed: %s", strerror(errno));
    return;
  }
  struct sockaddr_un addr = control_addr();
  if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0
      || listen(lfd, 8) != 0) {
    logln("control: cannot bind %s: %s", g_sock_path, strerror(errno));
    close(lfd);
    return;
  }
  // Off the main queue, which a hung yabai blocks: a press has to be stamped when it arrives, not when it is read.
  g_control_q = dispatch_queue_create("dev.zilly.spacesd.control", DISPATCH_QUEUE_SERIAL);
  static dispatch_source_t src;
  src = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)lfd, 0, g_control_q);
  dispatch_source_set_event_handler(src, ^{ accept_request(lfd); });
  dispatch_resume(src);
  logln("control: listening on %s", g_sock_path);
}

bool control_request(int argc, const char** argv, char* reply, size_t rsz) {
  char buf[sizeof(int) + MAX_REQUEST];
  int total = yabai_frame(buf, sizeof(buf), argc, argv);
  if (total < 0) { fprintf(stderr, "message too long\n"); return false; }
  int fd = control_connect();
  if (fd < 0) { fprintf(stderr, "spacesd not running (%s)\n", g_sock_path); return false; }
  // Longer than any command takes; without it a stuck daemon hangs hotkeys and scripts/live.sh with it.
  struct timeval tv = {.tv_sec = 30};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  send(fd, buf, (size_t)total, 0);
  shutdown(fd, SHUT_WR);
  size_t n = 0;
  ssize_t r = 0;
  while (n < rsz - 1 && (r = recv(fd, reply + n, rsz - 1 - n, 0)) > 0) n += (size_t)r;
  close(fd);
  reply[n] = '\0';
  if (r < 0 || n == 0) { fprintf(stderr, "spacesd does not answer (%s)\n", g_sock_path); return false; }
  return true;
}
