// spacesd — native space-policy daemon entry point and event wiring.
#include "autofocus.h"
#include "ccm.h"
#include "control.h"
#include "mirror.h"
#include "reload.h"
#include "render.h"
#include "skylight.h"
#include "state.h"
#include "workspace.h"

#include <dispatch/dispatch.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sysexits.h>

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

static int client_main(int argc, char** argv) {
  char reply[8192];
  if (!control_request(argc, (const char**)argv, reply, sizeof(reply))) return 1;
  printf("%s\n", reply);
  if (strncmp(reply, "err: dropped", 12) == 0) return EX_TEMPFAIL; // skhdrc tells it from a refusal
  return strncmp(reply, "err", 3) == 0 ? 1 : 0;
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

  if (control_daemon_running()) {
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
