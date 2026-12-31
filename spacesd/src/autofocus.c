#include "autofocus.h"
#include "mirror.h"
#include "model.h"
#include "skylight.h"
#include "state.h"
#include "workspace.h"
#include <string.h>
#include <unistd.h>

#define MAX_DEPARTING_WIDS 8

static struct autofocus_state g_af;
static uint64_t g_watch_gen = 0;
static uint64_t g_recheck_gen = 0;
// Windows already announced destroyed/minimized by AX but still fading out in WindowServer.
static uint32_t g_departing[MAX_DEPARTING_WIDS];
static int g_ndeparting = 0;

static void departing_clear(void) { g_ndeparting = 0; }

static void departing_add(uint32_t wid) {
  if (wid == 0) return;
  for (int i = 0; i < g_ndeparting; i++)
    if (g_departing[i] == wid) return;
  if (g_ndeparting < MAX_DEPARTING_WIDS) {
    g_departing[g_ndeparting++] = wid;
  } else {
    memmove(g_departing, g_departing + 1, sizeof(g_departing[0]) * (MAX_DEPARTING_WIDS - 1));
    g_departing[MAX_DEPARTING_WIDS - 1] = wid;
  }
}

static void departing_remove(uint32_t wid) {
  for (int i = 0; i < g_ndeparting; i++) {
    if (g_departing[i] == wid) {
      g_departing[i] = g_departing[--g_ndeparting];
      return;
    }
  }
}

static bool front_has_window_on(uint64_t sid, pid_t front) {
  if (sid == 0 || front <= 0) return false;
  struct zwin z[MAX_WINDOWS];
  int nz = sls_space_windows_zorder(sid, front, getpid(), z, MAX_WINDOWS);
  return autofocus_has_front_window(z, nz, front, g_departing, g_ndeparting);
}

// A window entering native fullscreen is on no space's list until it arrives, so it looks closed. Its new space is
// listed already, and only then does a fullscreen space have no window.
static bool window_entering_fullscreen(void) {
  if (!rebuild_spaces() || !rebuild_windows()) return false;
  for (int i = 0; i < g_nsp; i++)
    if (g_sp[i].fullscreen && !g_sp[i].visible && win_on_sid(g_sp[i].sid) == 0) return true;
  return false;
}

// Freshly launched apps reject AX subscriptions (kAXErrorCannotComplete) until their AX server starts.
static void watch_with_retry(pid_t pid, uint64_t wgen, int attempt) {
  static const int backoff_ms[] = {150, 300, 600, 1200};
  if (wgen != g_watch_gen) return;
  if (pid <= 0 || pid == getpid()) {
    sls_ax_unwatch();
    return;
  }
  bool ok = sls_ax_watch_pid(pid, autofocus_window_event);
  if (ok) {
    uint64_t sid = SLSGetActiveSpace(g_cid);
    if (!g_af.pending && sid == g_af.active_sid && pid == g_af.front_pid && !g_af.had_window) {
      if (front_has_window_on(sid, pid)) g_af.had_window = true;
    }
    return;
  }
  if (!sls_ax_trusted() || attempt >= (int)(sizeof(backoff_ms) / sizeof(backoff_ms[0])))
    return;
  spacesd_after_ms(backoff_ms[attempt], ^{
    if (wgen != g_watch_gen || workspace_frontmost_pid() != pid) return;
    watch_with_retry(pid, wgen, attempt + 1);
  });
}

static void sync_watch(pid_t front) {
  uint64_t wgen = ++g_watch_gen;
  watch_with_retry(front, wgen, 0);
}

static void autofocus_settle(uint64_t seq) {
  uint64_t sid = SLSGetActiveSpace(g_cid);
  pid_t front = workspace_frontmost_pid();
  pid_t self_pid = getpid();
  struct zwin z[MAX_WINDOWS];
  int nz = sls_space_windows_zorder(sid, front, self_pid, z, MAX_WINDOWS);
  bool has = autofocus_has_front_window(z, nz, front, g_departing, g_ndeparting);
  bool alive = workspace_app_is_active_alive(front);
  bool busy = g_shadow || mirror_busy();
  if (!autofocus_should_focus_on_settle(&g_af, seq, sid, front, self_pid,
                                        alive, busy, has, g_gen, g_app_gen))
    return;
  if (!sls_ax_trusted() || window_entering_fullscreen()) return;
  struct zwin cands[16];
  int nc = autofocus_pick_candidates(z, nz, front, self_pid,
                                     g_departing, g_ndeparting, cands, 16);
  departing_clear();
  for (int i = 0; i < nc; i++) {
    if (sls_window_ax_focus_visible(cands[i].pid, cands[i].wid)) {
      logln("autofocus: sid=%llu from pid=%d -> wid=%u pid=%d",
            (unsigned long long)sid, (int)front, cands[i].wid, (int)cands[i].pid);
      return;
    }
  }
}

// Fallback when AX did not supply the departing wid: poll until WindowServer orders it out.
static void schedule_orderout_recheck(uint64_t rgen, uint64_t orig_sid, pid_t orig_pid,
                                      uint64_t orig_gen, uint64_t orig_app_gen,
                                      int elapsed_ms, int remaining) {
  if (remaining <= 0 || rgen != g_recheck_gen) return;
  spacesd_after_ms(AUTOFOCUS_RECHECK_MS, ^{
    if (rgen != g_recheck_gen) return;
    if (g_gen != orig_gen || g_app_gen != orig_app_gen) return;
    if (SLSGetActiveSpace(g_cid) != orig_sid) return;
    if (workspace_frontmost_pid() != orig_pid) return;
    if (!workspace_app_is_active_alive(orig_pid) || g_shadow || mirror_busy()) return;
    int next_elapsed = elapsed_ms + AUTOFOCUS_RECHECK_MS;
    if (!front_has_window_on(orig_sid, orig_pid)) {
      uint64_t seq = 0;
      if (autofocus_on_window_event(&g_af, orig_sid, orig_pid, getpid(), true, false,
                                    false, g_gen, g_app_gen, &seq)) {
        int rem_settle = AUTOFOCUS_SETTLE_MS - next_elapsed;
        if (rem_settle <= 0) {
          autofocus_settle(seq);
        } else {
          spacesd_after_ms(rem_settle, ^{ autofocus_settle(seq); });
        }
      }
      return;
    }
    schedule_orderout_recheck(rgen, orig_sid, orig_pid, orig_gen, orig_app_gen,
                              next_elapsed, remaining - 1);
  });
}

void autofocus_init(void) {
  memset(&g_af, 0, sizeof(g_af));
  g_watch_gen = 0;
  g_recheck_gen = 0;
  departing_clear();
  autofocus_space_sync();
}

void autofocus_space_sync(void) {
  g_recheck_gen++;
  departing_clear();
  uint64_t sid = SLSGetActiveSpace(g_cid);
  pid_t front = workspace_frontmost_pid();
  bool has = front_has_window_on(sid, front);
  autofocus_on_space_sync(&g_af, sid, front, has);
  sync_watch(front);
}

void autofocus_refresh_watch(void) {
  uint64_t sid = SLSGetActiveSpace(g_cid);
  pid_t front = workspace_frontmost_pid();
  if (front > 0 && front != getpid())
    sls_ax_watch_pid(front, autofocus_window_event);
  if (!g_af.pending && sid == g_af.active_sid && front == g_af.front_pid && !g_af.had_window) {
    if (front_has_window_on(sid, front)) g_af.had_window = true;
  }
}

void autofocus_app_activated(pid_t pid) {
  g_recheck_gen++;
  departing_clear();
  uint64_t sid = SLSGetActiveSpace(g_cid);
  bool has = front_has_window_on(sid, pid);
  autofocus_on_app_activated(&g_af, sid, pid, has);
  sync_watch(pid);
}

void autofocus_app_terminated(pid_t pid) {
  pid_t cur = g_af.front_pid;
  autofocus_on_app_terminated(&g_af, pid);
  if (pid > 0 && pid == cur) {
    g_watch_gen++;
    g_recheck_gen++;
    departing_clear();
    sls_ax_unwatch();
  }
}

void autofocus_app_hidden(pid_t pid) {
  if (pid > 0 && pid == g_af.front_pid) {
    g_recheck_gen++;
    departing_clear();
  }
  autofocus_on_app_hidden(&g_af, pid);
}

void autofocus_window_event(pid_t pid, uint32_t wid, const char* kind) {
  (void)pid;
  if (kind && wid != 0) {
    if (strcmp(kind, "destroyed") == 0 || strcmp(kind, "miniaturized") == 0)
      departing_add(wid);
    else if (strcmp(kind, "created") == 0 || strcmp(kind, "deminiaturized") == 0)
      departing_remove(wid);
  }
  uint64_t sid = SLSGetActiveSpace(g_cid);
  pid_t front = workspace_frontmost_pid();
  pid_t self_pid = getpid();
  bool has = front_has_window_on(sid, front);
  bool alive = workspace_app_is_active_alive(front);
  bool busy = g_shadow || mirror_busy();
  uint64_t seq = 0;

  if (autofocus_on_window_event(&g_af, sid, front, self_pid, alive, busy, has,
                                g_gen, g_app_gen, &seq)) {
    g_recheck_gen++;
    spacesd_after_ms(AUTOFOCUS_SETTLE_MS, ^{
      autofocus_settle(seq);
    });
    return;
  }

  if (has && !busy && alive && g_af.had_window && kind) {
    int tries = 0;
    if (strcmp(kind, "destroyed") == 0) tries = AUTOFOCUS_DESTROY_RECHECKS;
    else if (strcmp(kind, "miniaturized") == 0) tries = AUTOFOCUS_MINIMIZE_RECHECKS;
    if (tries > 0)
      schedule_orderout_recheck(++g_recheck_gen, sid, front, g_gen, g_app_gen, 0, tries);
  }
}
