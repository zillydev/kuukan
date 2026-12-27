// spacesd — native space-policy daemon entry point, control socket, and event wiring.
#include "actions.h"
#include "autofocus.h"
#include "ccm.h"
#include "mirror.h"
#include "reload.h"
#include "render.h"
#include "skylight.h"
#include "state.h"
#include "workspace.h"
#include "yabai_ipc.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

// Carbon loop delivers CGS/AppKit notifications; bare CFRunLoopRun does not.
extern int RunApplicationEventLoop(void);

void spacesd_after_ms(int ms, void (^block)(void)) {
  if (ms <= 0) {
    dispatch_async(dispatch_get_main_queue(), block);
  } else {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), block);
  }
}

#define MAX_REQUEST 4096

static void serve_client(int fd) {
  struct timeval tv = {.tv_sec = 0, .tv_usec = 500000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  int len = 0;
  if (recv(fd, &len, sizeof(int), MSG_WAITALL) != sizeof(int)
      || len <= 0 || len > MAX_REQUEST) {
    close(fd);
    return;
  }
  char buf[MAX_REQUEST + 1];
  if (recv(fd, buf, (size_t)len, MSG_WAITALL) != len) {
    close(fd);
    return;
  }
  buf[len] = '\0';
  char* argv[16];
  int argc = yabai_unframe(buf, len, argv, 16);
  static char reply[8192];
  handle_command(argc, argv, reply, sizeof(reply));
  send(fd, reply, strlen(reply), 0);
  close(fd);
}

static bool daemon_already_running(void) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  bool live = connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0;
  close(fd);
  return live;
}

static void control_server_start(void) {
  unlink(g_sock_path);
  int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (lfd < 0) {
    logln("control: socket failed: %s", strerror(errno));
    return;
  }
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0
      || listen(lfd, 8) != 0) {
    logln("control: cannot bind %s: %s", g_sock_path, strerror(errno));
    close(lfd);
    return;
  }
  dispatch_source_t src = dispatch_source_create(
      DISPATCH_SOURCE_TYPE_READ, (uintptr_t)lfd, 0, dispatch_get_main_queue());
  dispatch_source_set_event_handler(src, ^{
    int fd = accept(lfd, NULL, NULL);
    if (fd >= 0) serve_client(fd);
  });
  dispatch_resume(src);
  logln("control: listening on %s", g_sock_path);
}

static int client_main(int argc, char** argv) {
  char buf[sizeof(int) + MAX_REQUEST];
  int total = yabai_frame(buf, sizeof(buf), argc, (const char**)argv);
  if (total < 0) { fprintf(stderr, "message too long\n"); return 1; }
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) { fprintf(stderr, "socket failed\n"); return 1; }
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
    fprintf(stderr, "spacesd not running (%s)\n", g_sock_path);
    close(fd);
    return 1;
  }
  // Longer than any command takes; without it a stuck daemon hangs hotkeys and scripts/live.sh with it.
  struct timeval tv = {.tv_sec = 30};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  send(fd, buf, (size_t)total, 0);
  shutdown(fd, SHUT_WR);
  char rsp[8192];
  int n = 0;
  ssize_t r = 0;
  while (n < (int)sizeof(rsp) - 1 && (r = recv(fd, rsp + n, sizeof(rsp) - 1 - (size_t)n, 0)) > 0)
    n += (int)r;
  close(fd);
  if (r < 0 || n == 0) { fprintf(stderr, "spacesd does not answer (%s)\n", g_sock_path); return 1; }
  rsp[n] = '\0';
  printf("%s\n", rsp);
  return strncmp(rsp, "err", 3) == 0 ? 1 : 0;
}

static void on_space_event(void) { logln("event: space"); schedule_sync(); }
static void on_wake(void) { full_resync("wake"); }

static void sweep_timer_start(void) {
  dispatch_source_t t = dispatch_source_create(
      DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
  dispatch_source_set_timer(t, DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC, NSEC_PER_SEC / 2);
  dispatch_source_set_event_handler(t, ^{
    rebuild_windows();
    pin_borders_reconcile();
    snapshot_mirror_windows();
    ccm_poll();
    names_retry_save();
    refresh_badges();
    autofocus_refresh_watch();
    render(false);
  });
  dispatch_resume(t);
}

int main(int argc, char** argv) {
  const char* home = getenv("HOME");
  if (!home) { fprintf(stderr, "HOME unset\n"); return 1; }
  snprintf(g_names_path, sizeof(g_names_path), "%s/.config/spacesd/names", home);
  snprintf(g_old_names_path, sizeof(g_old_names_path),
           "%s/.config/sketchybar/space_names", home);
  snprintf(g_sock_path, sizeof(g_sock_path), "%s/.config/spacesd/sock", home);
  snprintf(g_pairs_path, sizeof(g_pairs_path), "%s/.config/spacesd/mirrors", home);

  bool shadow = false;
  enum cli_mode mode = parse_cli_args(argc, argv, &shadow);
  if (mode == CLI_HELP || mode == CLI_ERR) {
    fprintf(mode == CLI_HELP ? stdout : stderr,
            "usage: spacesd [--shadow] | spacesd -m <command> [args...]\n");
    return mode == CLI_HELP ? 0 : 2;
  }
  if (mode == CLI_CLIENT)
    return client_main(argc - 2, argv + 2);
  g_shadow = shadow;

  if (daemon_already_running()) {
    fprintf(stderr, "spacesd: already running (%s)\n", g_sock_path);
    return 1;
  }

  signal(SIGPIPE, SIG_IGN);
  char dir[560];
  snprintf(dir, sizeof(dir), "%s/.config/spacesd", home);
  mkdir(dir, 0755);

  sls_init();
  rebuild_spaces();
  names_load_or_migrate();
  mirrors_forget_named();
  config_reload();
  full_resync("startup");
  mirror_init_displays(g_ndisplays);
  mirrors_persist();

  sls_register_space_notifications(on_space_event);
  workspace_observe(on_space_event, on_wake);
  workspace_observe_apps(autofocus_app_activated, autofocus_app_terminated,
                         autofocus_app_hidden);
  autofocus_init();
  CGDisplayRegisterReconfigurationCallback(on_display_reconfig, NULL);
  control_server_start();
  sweep_timer_start();
  papp_timer_start();

  logln("spacesd up: displays=%d spaces=%d windows=%d names=%d ccm=%d papps=%d shadow=%d ax=%d",
        g_ndisplays, g_nsp, g_nwin, g_nnames, g_nccm, g_cfg.npapps, g_shadow,
        sls_ax_trusted() ? 1 : 0);
  RunApplicationEventLoop();
  return 0;
}
