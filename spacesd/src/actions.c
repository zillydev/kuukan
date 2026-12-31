#include "actions.h"
#include "state.h"
#include "render.h"
#include "mirror.h"
#include "reload.h"
#include "skylight.h"
#include "workspace.h"
#include "yabai_ipc.h"
#include <dispatch/dispatch.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint32_t app_wid_for_pid(pid_t pid, int pinned_idx) {
  uint64_t psid = g_sp[pinned_idx].sid;
  for (int w = 0; w < g_nwin; w++)
    if (g_win[w].pid == pid && g_win[w].sid == psid) return g_win[w].wid;
  for (int w = 0; w < g_nwin; w++)
    if (g_win[w].pid == pid) return g_win[w].wid;
  return 0;
}

// Raise via Dock z-order, then activate through Accessibility (PWA-safe, no yabai window --focus).
static void app_claim(pid_t pid, uint32_t wid) {
  yabai_sa_window_order(wid, 1, 0);
  if (!sls_window_ax_focus(pid, wid)) {
    sls_window_set_front(wid);
    workspace_activate_pid(pid);
    sls_window_make_key(wid);
  }
}

static bool app_settled(uint32_t wid) {
  if (!sls_window_is_front(wid)) return false;
  uint32_t skip[32];
  int nskip = 0;
  for (int w = 0; w < g_nwin && nskip < 32; w++) {
    if (!g_win[w].sticky || g_win[w].wid == wid) continue;
    bool dup = false;
    for (int k = 0; k < nskip; k++) if (skip[k] == g_win[w].wid) { dup = true; break; }
    if (!dup) skip[nskip++] = g_win[w].wid;
  }
  return sls_frontmost_window(skip, nskip) == wid;
}

// Hold focus across macOS's post-switch re-home; newer presses cancel via g_app_gen.
static void app_hold(pid_t pid, uint32_t wid, uint64_t gen, int tick, int stable) {
  if (gen != g_app_gen) return;
  if (app_settled(wid)) stable++;
  else { app_claim(pid, wid); stable = 0; }
  bool done = (tick >= 40 && stable >= 12) || tick >= 150;
  if (done) return;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_MSEC),
                 dispatch_get_main_queue(), ^{
    app_hold(pid, wid, gen, tick + 1, stable);
  });
}

// "w4" is workspace 4, as the hotkeys count; "4" is Mission Control's space 4 on any display, as bar items do.
static int find_target(const char* arg, char* reply, size_t rsz) {
  int t = arg[0] == 'w' ? workspace_index(g_sp, g_nsp, atoi(arg + 1)) : sp_by_mc(atoi(arg));
  if (t < 0) snprintf(reply, rsz, "err: no space %s", arg);
  return t;
}

static void cmd_focus(int t, char* reply, size_t rsz) {
  g_app_gen++;
  // Dock-switch the windowed half of a pair so macOS does not yank focus to another space's MRU app.
  uint64_t active = SLSGetActiveSpace(g_cid);
  int ai = sp_by_sid(active);
  int near_display = ai >= 0 ? g_sp[ai].display : 1;
  int dock = t;
  if (g_sp[t].display != near_display && g_sp[t].pair >= 0)
    dock = g_sp[t].pair;
  int sa = g_sp[dock].pair;
  if (win_on_sid(g_sp[dock].sid) == 0 && sa >= 0 && win_on_sid(g_sp[sa].sid) > 0) {
    int tmp = dock; dock = sa; sa = tmp;
  }
  g_gen++;
  char err[128] = "";
  bool dock_ok = false;
  if (!yabai_agrees(dock)) {
    snprintf(err, sizeof(err), "yabai out of sync");
  } else {
    dock_ok = yabai_cmdf(err, sizeof(err), "space --focus %d", g_sp[dock].mc);
  }
  if (sa >= 0) yabai_sa_space_switch(g_sp[sa].sid);
  if (!dock_ok) { snprintf(reply, rsz, "ok (%s)", err); return; }
  snprintf(reply, rsz, "ok");
}

static void cmd_app(const char* name, char* reply, size_t rsz) {
  pid_t pid = workspace_pid_for_app(name);
  if (!pid) { snprintf(reply, rsz, "ok: %s not running", name); return; }
  rebuild_spaces();
  int p = sp_by_mc(PINNED);
  if (p < 0) { snprintf(reply, rsz, "err: no pinned space"); return; }
  rebuild_windows();
  uint32_t wid = app_wid_for_pid(pid, p);
  if (!wid) {
    workspace_activate_app(name);
    snprintf(reply, rsz, "ok: %s (no window, activated)", name);
    return;
  }
  g_gen++;
  if (!g_sp[p].visible) yabai_sa_space_switch(g_sp[p].sid);
  app_claim(pid, wid);
  app_hold(pid, wid, ++g_app_gen, 0, 0);
  logln("app: %s (wid=%u)", name, wid);
  snprintf(reply, rsz, "ok");
}

static bool create_space_on(int d, struct sp* made, char* err, size_t errsz) {
  struct sid_set seen;
  snapshot_spaces(&seen);
  if (yabai_display_count() < d) { snprintf(err, errsz, "yabai does not answer or lacks display %d", d); return false; }
  if (!yabai_cmdf(err, errsz, "space --create %d", d)) return false;
  int nu = wait_new_space(&seen);
  if (nu < 0) { snprintf(err, errsz, "new space not found"); return false; }
  if (g_sp[nu].display != d) {
    int on = g_sp[nu].display;
    char why[128] = "";
    nu = spare_space(g_sp[nu].sid, why, sizeof(why));
    if (nu >= 0) destroy_space(nu, why, sizeof(why));
    snprintf(err, errsz, "new space landed on d%d%s%s", on, *why ? ", " : "", why);
    return false;
  }
  *made = g_sp[nu];
  int last = last_space_on(g_sp, g_nsp, d);
  if (last >= 0 && last != nu) {
    reorder_space(nu, last, err, errsz);
    settled_spaces();
  }
  return true;
}

static void cmd_create(const char* name, char* reply, size_t rsz) {
  char err[128] = "";
  struct sp workspace, mirror;
  if (!create_space_on(1, &workspace, err, sizeof(err))) {
    snprintf(reply, rsz, "err: create: %s", err);
    return;
  }
  if (name && *name) names_set(workspace.uuid, name);
  int p = sp_by_uuid(workspace.uuid);
  bool two = g_ndisplays >= 2;
  // Display 2 may have a spare space, such as the one it came with when there was no workspace to mirror.
  if (two && p >= 0 && g_sp[p].pair < 0 && mirrors_recordable()) {
    if (create_space_on(2, &mirror, err, sizeof(err))) mirror_record_new(&mirror);
    else logln("create: mirror: %s", err);
  }
  full_resync("create");
  if (two) mirrors_remember();
  p = sp_by_uuid(workspace.uuid);
  if (p >= 0) {
    char freply[128] = "";
    cmd_focus(p, freply, sizeof(freply));
    if (strncmp(freply, "err", 3) == 0) logln("create: focus: %s", freply);
  }
  snprintf(reply, rsz, "ok: created%s%s", name && *name ? " " : "",
           name ? name : "");
}

#define FIT_PASSES 10
#define FIT_PASS_MS 80

static bool rect_eq(struct rect a, struct rect b) {
  return fabs(a.x - b.x) < 1.0 && fabs(a.y - b.y) < 1.0
      && fabs(a.w - b.w) < 1.0 && fabs(a.h - b.h) < 1.0;
}

static bool window_live_rect(uint32_t wid, struct rect* out) {
  CGRect f;
  if (SLSGetWindowBounds(g_cid, wid, &f) != kCGErrorSuccess) return false;
  *out = (struct rect){f.origin.x, f.origin.y, f.size.width, f.size.height};
  return true;
}

static CGRect cg_rect(struct rect r) { return CGRectMake(round(r.x), round(r.y), round(r.w), round(r.h)); }

static bool window_set_rect(pid_t pid, uint32_t wid, struct rect r) {
  bool ok = sls_window_ax_set_frame(pid, wid, cg_rect(r));
  if (!ok) logln("window %u: could not set its frame (ax=%d)", wid, sls_ax_trusted());
  return ok;
}

// The window server carries a window to its new display about 100 ms after the move, at its old size, and AppKit
// may then restore the frame it last had there. yabai's cached frame misses both, so passes read the live one.
static void fit_window_pass(uint32_t wid, pid_t pid, uint64_t sid, int left, struct rect tried) {
  if (left <= 0) return;
  spacesd_after_ms(FIT_PASS_MS, ^{
    struct rect disp = {0}, cur;
    if (!window_live_rect(wid, &cur)) return;
    // Ask once per frame: `tried` starts as the frame on the old display, so a window that has not arrived is left
    // alone, and one that refuses the size (fixed or minimum size) keeps the frame it had.
    if (rect_eq(cur, tried)) { fit_window_pass(wid, pid, sid, left - 1, tried); return; }
    if (!rebuild_windows()) { fit_window_pass(wid, pid, sid, left - 1, tried); return; }
    uint64_t on = 0, dest = sid;
    for (int w = 0; w < g_nwin && !on; w++)
      if (g_win[w].wid == wid) on = g_win[w].sid;
    // macOS moved the window on if its destination was destroyed meanwhile (a second alt+w).
    if (sp_by_sid(dest) < 0 && on) dest = on;
    int si = sp_by_sid(dest);
    if (on != dest || si < 0 || !workspace_display_bounds(g_sp[si].display_id, &disp.x, &disp.y, &disp.w, &disp.h)) {
      fit_window_pass(wid, pid, dest, left - 1, tried);
      return;
    }
    struct rect want = fit_rect(display_usable_rect(disp, g_cfg.bar_height), cur);
    bool ok = rect_eq(cur, want);
    if (!ok) {
      ok = window_set_rect(pid, wid, want);
      logln("fit: window %u %.0f,%.0f %.0fx%.0f -> %.0f,%.0f %.0fx%.0f%s", wid, cur.x, cur.y, cur.w, cur.h,
            want.x, want.y, want.w, want.h, ok ? "" : " (failed)");
    }
    // A failed call is tried again, but costs three passes: a hung app blocks this queue for each one.
    fit_window_pass(wid, pid, dest, left - (ok ? 1 : 3), ok ? cur : tried);
  });
}

// Gives keyboard focus back to a pair after raw switches; never Dock-switches an empty space.
static void focus_windowed_half(uint64_t sid) {
  int i = sp_by_sid(sid), dock = -1;
  if (i < 0) return;
  if (win_on_sid(sid) > 0) dock = i;
  else if (g_sp[i].pair >= 0 && win_on_sid(g_sp[g_sp[i].pair].sid) > 0) dock = g_sp[i].pair;
  char err[128] = "";
  if (dock >= 0 && yabai_agrees(dock)) yabai_cmdf(err, sizeof(err), "space --focus %d", g_sp[dock].mc);
}

static void refuse_unclear(char* reply, size_t rsz) {
  snprintf(reply, rsz, "err: the space list is unclear, try again");
  schedule_sync(); // the table now holds that list
}

// The workspace a command is about, or -1 with the reply set.
static int command_primary(char* reply, size_t rsz) {
  int p = settled_primary();
  if (p < 0) refuse_unclear(reply, rsz);
  else if (mirrors_swapped()) { snprintf(reply, rsz, "refused: the displays have traded places"); return -1; }
  return p;
}

static void cmd_destroy(char* reply, size_t rsz) {
  int p = command_primary(reply, rsz);
  if (p < 0) return;
  if (g_sp[p].mc <= PINNED) { snprintf(reply, rsz, "refused: pinned"); return; }
  if (g_sp[p].fullscreen) { snprintf(reply, rsz, "refused: fullscreen"); return; }

  struct destroy_plan plan = plan_destroy(g_sp, g_nsp, p, mirror_on_record(p));
  if (!plan.allowed) {
    snprintf(reply, rsz, "refused: last space on display");
    return;
  }

  char p_uuid[40], s_uuid[40] = "";
  memcpy(p_uuid, g_sp[p].uuid, 40);
  if (plan.mirror >= 0) memcpy(s_uuid, g_sp[plan.mirror].uuid, 40);
  uint64_t s_sid = plan.mirror >= 0 ? g_sp[plan.mirror].sid : 0;
  uint64_t t_sid = plan.d1_target >= 0 ? g_sp[plan.d1_target].sid : 0;
  uint64_t mt_sid = plan.mirror_target >= 0 ? g_sp[plan.mirror_target].sid : 0;

  // Switch both displays off via SA 0x02 before destroying (instant, no transition or MRU yank).
  g_gen++;
  if (t_sid && g_sp[p].visible)
    yabai_sa_space_switch(t_sid);
  if (s_sid && mt_sid && g_sp[plan.mirror].visible)
    yabai_sa_space_switch(mt_sid);

  // Destroy primary first so a failure never leaves D2 short of a mirror or wipes the primary's name.
  char err[128] = "";
  if (!destroy_space_to(p, t_sid, err, sizeof(err))) {
    logln("destroy: primary: %s", err);
    full_resync("destroy");
    snprintf(reply, rsz, "err: destroy: %s", err);
    return;
  }
  names_set(p_uuid, NULL);
  if (s_sid) forget_windows_of(s_uuid); // the mirror may outlive this command, and a display change would refill it

  for (int pass = 0; s_sid && pass < 4; pass++) {
    int si = find_space(s_sid);
    int dest = t_sid ? find_space(t_sid) : -1;
    if (dest < 0) dest = sp_by_mc(PINNED);
    if (si < 0 || dest < 0) break;
    if (!settled_windows()) break;
    int moved = 0;
    for (int w = 0; w < g_nwin; w++) {
      if (g_win[w].sid != s_sid || g_win[w].sticky) continue;
      struct rect before;
      bool has_before = window_live_rect(g_win[w].wid, &before);
      move_window(g_win[w].wid, dest);
      if (has_before && g_sp[si].display != g_sp[dest].display)
        fit_window_pass(g_win[w].wid, g_win[w].pid, g_sp[dest].sid, FIT_PASSES, before);
      moved++;
    }
    if (!moved) break;
    usleep(60000);
    rebuild_spaces();
  }
  if (s_sid && find_space(s_sid) >= 0) {
    int si = spare_space(s_sid, err, sizeof(err));
    // One that stays is an orphan mirror, which the sweep looks after.
    if (si < 0 || !destroy_space_to(si, mt_sid, err, sizeof(err))) logln("destroy: mirror: %s", err);
  }

  full_resync("destroy");
  focus_windowed_half(t_sid);
  snprintf(reply, rsz, "ok");
}

static void cmd_move(const char* dir, char* reply, size_t rsz) {
  int p = command_primary(reply, rsz);
  if (p < 0) return;
  if (g_sp[p].num == 0) { snprintf(reply, rsz, "refused"); return; }
  int step = strcmp(dir, "left") == 0 ? -1 : strcmp(dir, "right") == 0 ? 1 : 0;
  int ti = step ? workspace_index(g_sp, g_nsp, g_sp[p].num + step) : -1;
  if (ti < 0) { snprintf(reply, rsz, "refused: boundary"); return; }

  uint64_t p_sid = g_sp[p].sid, s_sid = 0, st_sid = 0;
  int m = mirror_on_record(p), tm = mirror_on_record(ti);
  if (m < 0 && tm < 0) { m = g_sp[p].pair; tm = g_sp[ti].pair; }
  if (m >= 0 && tm >= 0) { s_sid = g_sp[m].sid; st_sid = g_sp[tm].sid; }
  char err[128] = "";
  g_gen++;
  if (!reorder_space(p, ti, err, sizeof(err))) {
    if (yabai_silent()) mirror_order_unknown();
    snprintf(reply, rsz, "err: move: %s", err);
    return;
  }
  int si = sp_by_sid(s_sid), sti = sp_by_sid(st_sid);
  if (s_sid && (si < 0 || sti < 0 || !reorder_space(si, sti, err, sizeof(err)))) {
    logln("move: mirror: %s", err);
    mirror_order_unknown();
  }
  full_resync("move");
  focus_windowed_half(p_sid);
  snprintf(reply, rsz, "ok");
}

static void cmd_rename(const char* name, char* reply, size_t rsz) {
  int p = command_primary(reply, rsz);
  if (p < 0) return;
  if (g_sp[p].num == 0) { snprintf(reply, rsz, "refused"); return; }
  char uuid[40];
  memcpy(uuid, g_sp[p].uuid, sizeof(uuid));
  int num = g_sp[p].num;
  bool saved = names_set(uuid, name);
  if (name && *name && !name_for_uuid(uuid)) { snprintf(reply, rsz, "err: no room for the name, try again"); return; }
  mirrors_forget_named();
  render(false);
  snprintf(reply, rsz, "ok: %d=%s%s", num, name ? name : "",
           saved ? "" : " (not saved yet, trying again; see the log)");
}

static void cmd_send(const char* target, char* reply, size_t rsz) {
  g_app_gen++;
  if (!settled_spaces()) { refuse_unclear(reply, rsz); return; }
  int t = find_target(target, reply, rsz);
  if (t < 0) return;
  int p = (g_sp[t].display == 1) ? t : (g_sp[t].pair >= 0 ? g_sp[t].pair : t);

  uint32_t wid = 0;
  int cur_mc = -1;
  pid_t pid = 0;
  char out[8192];
  for (int tries = 0; tries < 4 && wid == 0 && !yabai_silent(); tries++) {
    const char* qv[] = {"query", "--windows", "--window"};
    if (yabai_query(out, sizeof(out), 3, qv))
      yabai_parse_window(out, strlen(out), &wid, &cur_mc, &pid);
    if (wid == 0) usleep(120000);
  }
  if (wid == 0) { snprintf(reply, rsz, yabai_silent() ? "err: yabai is not answering" : "err: no focused window"); return; }

  int dest = p;
  if (cur_mc == g_sp[p].mc && g_sp[p].pair >= 0) dest = g_sp[p].pair;

  char err[128] = "";
  if (!yabai_agrees(dest)) { snprintf(reply, rsz, "err: yabai out of sync"); return; }
  struct rect before;
  bool has_before = window_live_rect(wid, &before);
  forget_mirror_window(wid); // first, as yabai may still carry out a command it did not answer
  if (!yabai_cmdf(err, sizeof(err), "window %u --space %d", wid, g_sp[dest].mc)) {
    snprintf(reply, rsz, "err: move: %s", err);
    return;
  }
  g_gen++;
  int src = sp_by_mc(cur_mc);
  if (has_before && src >= 0 && g_sp[src].display != g_sp[dest].display)
    fit_window_pass(wid, pid, g_sp[dest].sid, FIT_PASSES, before);
  yabai_cmdf(err, sizeof(err), "space --focus %d", g_sp[dest].mc);
  if (g_sp[dest].pair >= 0)
    yabai_sa_space_switch(g_sp[g_sp[dest].pair].sid);
  if (pid > 0) app_claim(pid, wid);
  snprintf(reply, rsz, "ok: window %u -> mc%d%s", wid, g_sp[dest].mc,
           dest == p ? "" : " (mirror)");
}

static bool query_window_by_id(uint32_t wid, struct yabai_win_info* out) {
  char buf[8192];
  if (wid == 0) {
    const char* qv[] = {"query", "--windows", "--window"};
    if (!yabai_query(buf, sizeof(buf), 3, qv)) return false;
  } else {
    char wbuf[16];
    snprintf(wbuf, sizeof(wbuf), "%u", wid);
    const char* qv[] = {"query", "--windows", "--window", wbuf};
    if (!yabai_query(buf, sizeof(buf), 4, qv)) return false;
  }
  if (!yabai_parse_window_detail(buf, strlen(buf), out)) return false;
  // yabai's frame is the old display's after a cross-display send.
  struct rect live;
  if (window_live_rect(out->wid, &live)) {
    out->x = live.x;
    out->y = live.y;
    out->w = live.w;
    out->h = live.h;
    out->has_frame = true;
  }
  return true;
}

// yabai has no record of some windows, as of one that an app restores straight into native fullscreen (macOS 27.0).
static bool window_from_server(uint32_t wid, pid_t pid, struct yabai_win_info* out) {
  if (!rebuild_windows()) return false;
  for (int w = 0; w < g_nwin; w++) {
    int si = g_win[w].wid == wid ? sp_by_sid(g_win[w].sid) : -1;
    struct rect r;
    if (si < 0 || !window_live_rect(wid, &r)) continue;
    *out = (struct yabai_win_info){.wid = wid, .pid = pid, .space = g_sp[si].mc, .display = g_sp[si].display,
                                   .x = r.x, .y = r.y, .w = r.w, .h = r.h, .has_frame = true, .is_floating = true,
                                   .is_native_fullscreen = g_sp[si].fullscreen, .is_sticky = g_win[w].sticky};
    return true;
  }
  return false;
}

// The focused window, or false with the reply set.
static bool focused_window(struct yabai_win_info* wi, char* reply, size_t rsz) {
  if (query_window_by_id(0, wi)) return true;
  // yabai drops its focused-window cache after a Space switch while a sticky window stays focused.
  pid_t pid = workspace_frontmost_pid();
  uint32_t ax_wid = sls_ax_focused_window(pid);
  if (ax_wid && (query_window_by_id(ax_wid, wi) || (!yabai_silent() && window_from_server(ax_wid, pid, wi)))) return true;
  snprintf(reply, rsz, yabai_silent() ? "err: yabai is not answering" : "err: no focused window");
  return false;
}

// The focused window and the index of its space, or false with the reply set.
static bool focused_on_screen(struct yabai_win_info* wi, int* si, char* reply, size_t rsz) {
  rebuild_spaces();
  if (!focused_window(wi, reply, rsz)) return false;
  *si = sp_by_mc(wi->space);
  if (*si < 0) { refuse_unclear(reply, rsz); return false; }
  // The front app keeps its focused window when the user goes to a space without one. For a sticky window yabai may
  // name a hidden space, but one on the right display (seen on macOS 27.0).
  if (!wi->is_sticky && !g_sp[*si].visible) { snprintf(reply, rsz, "err: no focused window"); return false; }
  return true;
}

// The focused window if its frame is free to change, and its display's bounds, or false with the reply set.
static bool placeable_window(struct yabai_win_info* wi, struct rect* disp, char* reply, size_t rsz) {
  int si;
  if (!focused_on_screen(wi, &si, reply, rsz)) return false;
  if (!wi->has_frame) { snprintf(reply, rsz, "err: no focused window"); return false; }
  if (wi->is_native_fullscreen || wi->is_tiled) {
    snprintf(reply, rsz, "err: window is %s", wi->is_tiled ? "tiled" : "in native fullscreen");
    return false;
  }
  if (!workspace_display_bounds(g_sp[si].display_id, &disp->x, &disp->y, &disp->w, &disp->h)) {
    snprintf(reply, rsz, "err: display bounds unavailable");
    return false;
  }
  return true;
}

static void refuse_window(uint32_t wid, const char* why, char* reply, size_t rsz) {
  if (sls_ax_trusted()) snprintf(reply, rsz, "err: window %u %s", wid, why);
  else snprintf(reply, rsz, "err: window %u: no Accessibility permission, run spacesd -m axprompt", wid);
}

static void refuse_frame(const char* cmd, uint32_t wid, struct rect want, char* reply, size_t rsz) {
  logln("%s: window %u refused %.0f,%.0f %.0fx%.0f (ax=%d)", cmd, wid, want.x, want.y, want.w, want.h, sls_ax_trusted());
  refuse_window(wid, "refused the frame", reply, rsz);
}

#define REACH_WAIT_MS 500
#define REACH_POLL_US 15000

// The live frame trails the resize, and a window with a size limit or a fixed shape accepts it but keeps its own.
static bool window_reaches(uint32_t wid, struct rect want) {
  // A clock, not a count of polls: on a busy Mac each sleep can take several times what was asked.
  uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + REACH_WAIT_MS * NSEC_PER_MSEC;
  struct rect cur;
  while (window_live_rect(wid, &cur)) {
    if (frame_reached(want, cur)) return true;
    if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= end) break;
    usleep(REACH_POLL_US);
  }
  return false;
}

// A window that cannot take the area's frame stays as it was.
static void snap_focused(const char* cmd, enum snap_area area, const char* done, char* reply, size_t rsz) {
  struct yabai_win_info wi;
  struct rect disp = {0};
  if (!placeable_window(&wi, &disp, reply, rsz)) return;
  struct rect was = rect_onto_display(disp, g_cfg.bar_height, (struct rect){wi.x, wi.y, wi.w, wi.h});
  struct rect want = snap_rect(disp, g_cfg.bar_height, area);
  bool ok = sls_window_ax_resize(wi.pid, wi.wid, cg_rect(want));
  if (ok && !window_reaches(wi.wid, want)) {
    window_set_rect(wi.pid, wi.wid, was);
    ok = false;
  }
  if (ok) snprintf(reply, rsz, "ok: window %u %s", wi.wid, done);
  else refuse_frame(cmd, wi.wid, want, reply, rsz);
}

static void cmd_snap(const char* side, char* reply, size_t rsz) {
  if (side && strcmp(side, "left") == 0) snap_focused("snap left", SNAP_LEFT, "snapped left", reply, rsz);
  else if (side && strcmp(side, "right") == 0) snap_focused("snap right", SNAP_RIGHT, "snapped right", reply, rsz);
  else snprintf(reply, rsz, "err: snap left|right");
}

// Moves only, so a window with a fixed size can be centred too.
static void cmd_center(char* reply, size_t rsz) {
  struct yabai_win_info wi;
  struct rect disp = {0};
  if (!placeable_window(&wi, &disp, reply, rsz)) return;
  struct rect want = center_rect(disp, g_cfg.bar_height, wi.w, wi.h);
  if (sls_window_ax_set_origin(wi.pid, wi.wid, CGPointMake(want.x, want.y)))
    snprintf(reply, rsz, "ok: window %u centered", wi.wid);
  else
    refuse_frame("center", wi.wid, want, reply, rsz);
}

static void theater_recenter_window(uint32_t wid, struct rect disp) {
  struct yabai_win_info wi;
  if (!query_window_by_id(wid, &wi) || !wi.has_frame) return;
  struct rect c = center_rect(disp, g_cfg.bar_height, wi.w, wi.h);
  if (fabs(wi.x - c.x) >= 1.0 || fabs(wi.y - c.y) >= 1.0)
    sls_window_ax_set_origin(wi.pid, wid, CGPointMake(c.x, c.y));
}

#define THEATER_SETTLE_PASSES 4
#define THEATER_SETTLE_MS 120

// The live frame trails the resize and aspect-ratio snaps (e.g. mpv), so the window is centred again as it settles.
static void theater_settle_pass(const char* uuid, uint32_t wid, uint64_t gen, int left) {
  if (left <= 0) return;
  struct { char u[40]; } target;
  snprintf(target.u, sizeof(target.u), "%s", uuid);
  spacesd_after_ms(THEATER_SETTLE_MS, ^{
    int idx = theater_find(g_theater, g_ntheater, target.u);
    if (idx < 0 || g_theater[idx].settle_gen != gen || g_theater[idx].wid != wid) return;
    int s = sp_by_uuid(target.u);
    struct rect d = {0};
    if (s < 0 || !workspace_display_bounds(g_sp[s].display_id, &d.x, &d.y, &d.w, &d.h)) return;
    struct yabai_win_info cur;
    if (query_window_by_id(wid, &cur) && cur.space == g_sp[s].mc) theater_recenter_window(wid, d);
    theater_settle_pass(target.u, wid, gen, left - 1);
  });
}

static void cmd_pin(char* reply, size_t rsz) {
  struct yabai_win_info wi;
  if (!focused_window(&wi, reply, rsz)) return;
  if (wi.is_native_fullscreen) {
    snprintf(reply, rsz, "err: window is in native fullscreen");
    return;
  }
  char err[128] = "";
  if (wi.is_sticky || wi.is_above) {
    if (wi.is_above && !yabai_cmdf(err, sizeof(err), "window %u --sub-layer auto", wi.wid)) {
      snprintf(reply, rsz, "err: unpin: %s", err);
      return;
    }
    if (wi.is_sticky && !yabai_cmdf(err, sizeof(err), "window %u --toggle sticky", wi.wid)) {
      snprintf(reply, rsz, "err: unpin: %s", err);
      return;
    }
    pin_border_remove(wi.wid);
    logln("pin: off wid=%u", wi.wid);
    snprintf(reply, rsz, "ok: window %u unpinned", wi.wid);
    return;
  }
  if (!yabai_cmdf(err, sizeof(err), "window %u --sub-layer above", wi.wid)) {
    snprintf(reply, rsz, "err: pin: %s", err);
    return;
  }
  if (!yabai_cmdf(err, sizeof(err), "window %u --toggle sticky", wi.wid)) {
    char rb[128] = "";
    yabai_cmdf(rb, sizeof(rb), "window %u --sub-layer auto", wi.wid);
    snprintf(reply, rsz, "err: pin: %s", err);
    return;
  }
  pin_border_add(wi.wid);
  logln("pin: on wid=%u", wi.wid);
  snprintf(reply, rsz, "ok: window %u pinned", wi.wid);
}

// Ends Theater mode on a space, putting its window back if that is still there; false if it was not on.
static bool theater_off(int si) {
  struct theater_entry ent;
  if (!theater_remove(g_theater, &g_ntheater, g_sp[si].uuid, &ent)) return false;
  workspace_backdrop_destroy(ent.panel);
  if (ent.wid != 0 && ent.has_saved_frame) {
    struct yabai_win_info cur;
    if (query_window_by_id(ent.wid, &cur) && cur.space == g_sp[si].mc) {
      window_set_rect(cur.pid, ent.wid, ent.saved_frame);
      char err[128] = "";
      if (ent.was_tiled) yabai_cmdf(err, sizeof(err), "window %u --toggle float", ent.wid);
    }
  }
  render(false);
  logln("theater: off mc=%d d%d %.8s wid=%u", g_sp[si].mc, g_sp[si].display, g_sp[si].uuid, ent.wid);
  return true;
}

static void cmd_theater(char* reply, size_t rsz) {
  rebuild_spaces();
  uint64_t active = SLSGetActiveSpace(g_cid);
  int si = sp_by_sid(active);
  if (si < 0) { snprintf(reply, rsz, "err: no active space"); return; }
  if (theater_off(si)) { snprintf(reply, rsz, "ok: theater off mc=%d", g_sp[si].mc); return; }
  if (g_sp[si].fullscreen) { snprintf(reply, rsz, "err: the space is in native fullscreen"); return; }

  char sp_uuid[40];
  memcpy(sp_uuid, g_sp[si].uuid, sizeof(sp_uuid));
  int sp_mc = g_sp[si].mc;
  int disp_idx = g_sp[si].display;
  uint32_t disp_id = g_sp[si].display_id;
  char err[128] = "";

  struct rect disp = {0};
  if (!workspace_display_bounds(disp_id, &disp.x, &disp.y, &disp.w, &disp.h)) {
    snprintf(reply, rsz, "err: display bounds unavailable");
    return;
  }

  struct theater_entry* ent = theater_add(g_theater, &g_ntheater, MAX_SPACES, sp_uuid);
  if (!ent) { snprintf(reply, rsz, "err: theater table full"); return; }
  uint64_t sgen = ++g_theater_gen;
  ent->settle_gen = sgen;

  bool sized = true;
  struct yabai_win_info wi;
  if (query_window_by_id(0, &wi) && wi.space == sp_mc
      && !wi.is_native_fullscreen && wi.has_frame) {
    ent->wid = wi.wid;
    ent->has_saved_frame = true;
    ent->saved_frame = rect_onto_display(disp, g_cfg.bar_height, (struct rect){wi.x, wi.y, wi.w, wi.h});
    ent->was_tiled = !wi.is_floating;
    if (ent->was_tiled)
      yabai_cmdf(err, sizeof(err), "window %u --toggle float", wi.wid);

    sized = window_set_rect(wi.pid, wi.wid, display_usable_rect(disp, g_cfg.bar_height));
    theater_recenter_window(wi.wid, disp);
    theater_settle_pass(sp_uuid, wi.wid, sgen, THEATER_SETTLE_PASSES);
  }

  uint32_t bwid = 0;
  ent->panel = workspace_backdrop_create(disp_id, &bwid);
  if (bwid > 0) yabai_sa_window_to_space(g_sp[si].sid, bwid);
  render(false);
  logln("theater: on mc=%d d%d %.8s wid=%u backdrop=%u", sp_mc, disp_idx, sp_uuid, ent->wid, bwid);
  snprintf(reply, rsz, "ok: theater on mc=%d wid=%u%s", sp_mc, ent->wid,
           sized ? "" : sls_ax_trusted() ? " (the window refused the size)"
                                         : " (window not resized: no Accessibility permission, run spacesd -m axprompt)");
}

static void cmd_fullscreen(char* reply, size_t rsz) {
  struct yabai_win_info wi;
  int si;
  if (!focused_on_screen(&wi, &si, reply, rsz)) return;
  // The app's own state decides the direction; yabai's follows it late.
  enum ax_fullscreen state = sls_window_ax_fullscreen(wi.pid, wi.wid);
  bool enter = state == AX_FULLSCREEN_OFF;
  const char* why = NULL;
  if (state == AX_FULLSCREEN_UNKNOWN) why = "did not answer";
  else if (state == AX_FULLSCREEN_NONE) why = "has no native fullscreen";
  // On its way there the window server lists the window nowhere, so its pin's border would go as if it had closed.
  else if (enter && (wi.is_sticky || wi.is_above)) why = "is pinned, unpin it first";
  bool ended_theater = false;
  if (!why && enter) {
    // The window leaves this space, and a later toggle-off here would not find it to put its frame back.
    int t = theater_find(g_theater, g_ntheater, g_sp[si].uuid);
    if (t >= 0 && g_theater[t].wid == wi.wid) ended_theater = theater_off(si);
  }
  if (!why && !sls_window_ax_set_fullscreen(wi.pid, wi.wid, enter))
    why = ended_theater ? "did not accept the change, Theater mode is off" : "did not accept the change";
  logln("fullscreen: window %u %s", wi.wid, why ? why : enter ? "enters" : "leaves");
  if (why) refuse_window(wi.wid, why, reply, rsz);
  else snprintf(reply, rsz, "ok: window %u %s fullscreen", wi.wid, enter ? "enters" : "leaves");
}

static void cmd_status(char* reply, size_t rsz) {
  if (rsz == 0) return;
  reply[0] = '\0';
  size_t off = 0;
  buf_appendf(reply, rsz, &off,
              "displays=%d spaces=%d windows=%d ccm=%d theater=%d pinned=%d gen=%llu shadow=%d ax=%d\n",
              g_ndisplays, g_nsp, g_nwin, g_nccm, g_ntheater, g_npinned,
              (unsigned long long)g_gen, g_shadow, sls_ax_trusted() ? 1 : 0);
  for (int i = 0; i < g_nsp && off + 160 < rsz; i++) {
    struct sp* s = &g_sp[i];
    const char* nm = NULL;
    if (s->display == 1) nm = name_for_uuid(s->uuid);
    else if (s->pair >= 0) nm = name_for_uuid(g_sp[s->pair].uuid);
    bool th = theater_find(g_theater, g_ntheater, s->uuid) >= 0;
    buf_appendf(reply, rsz, &off,
                "mc=%-2d d%d sid=%-5llu vis=%d pair=%-2d %s %s%s%s\n",
                s->mc, s->display, (unsigned long long)s->sid, s->visible,
                s->pair >= 0 ? g_sp[s->pair].mc : -1, s->uuid, nm ? nm : "",
                th ? (nm && *nm ? " [theater]" : "[theater]") : "",
                s->fullscreen ? "[fullscreen]" : "");
  }
}

void handle_command(int argc, char** argv, char* reply, size_t rsz) {
  reply[0] = '\0';
  if (argc < 1) { snprintf(reply, rsz, "err: empty"); return; }
  if (strcmp(argv[0], "focus") == 0 && argc >= 2) {
    int t = find_target(argv[1], reply, rsz);
    if (t >= 0) cmd_focus(t, reply, rsz);
  } else if (strcmp(argv[0], "send") == 0 && argc >= 2)
    cmd_send(argv[1], reply, rsz);
  else if (strcmp(argv[0], "app") == 0 && argc >= 2)
    cmd_app(argv[1], reply, rsz);
  else if (strcmp(argv[0], "axprompt") == 0)
    snprintf(reply, rsz, sls_ax_prompt() ? "ok: already trusted"
                                          : "ok: prompt shown, enable spacesd in Settings");
  else if (strcmp(argv[0], "create") == 0)
    cmd_create(argc >= 2 ? argv[1] : NULL, reply, rsz);
  else if (strcmp(argv[0], "destroy") == 0)
    cmd_destroy(reply, rsz);
  else if (strcmp(argv[0], "move") == 0 && argc >= 2)
    cmd_move(argv[1], reply, rsz);
  else if (strcmp(argv[0], "rename") == 0 && argc >= 2)
    cmd_rename(argv[1], reply, rsz);
  else if (strcmp(argv[0], "maximize") == 0)
    snap_focused("maximize", SNAP_FULL, "maximized", reply, rsz);
  else if (strcmp(argv[0], "snap") == 0)
    cmd_snap(argc >= 2 ? argv[1] : NULL, reply, rsz);
  else if (strcmp(argv[0], "center") == 0)
    cmd_center(reply, rsz);
  else if (strcmp(argv[0], "pin") == 0)
    cmd_pin(reply, rsz);
  else if (strcmp(argv[0], "theater") == 0)
    cmd_theater(reply, rsz);
  else if (strcmp(argv[0], "fullscreen") == 0)
    cmd_fullscreen(reply, rsz);
  else if (strcmp(argv[0], "repaint") == 0) {
    config_reload();
    full_resync("repaint");
    pin_borders_sync();
    papp_poll();
    snprintf(reply, rsz, "ok");
  } else if (strcmp(argv[0], "status") == 0)
    cmd_status(reply, rsz);
  else if (strcmp(argv[0], "shadow") == 0 && argc >= 2) {
    g_shadow = strcmp(argv[1], "on") == 0;
    if (!g_shadow) full_resync("shadow off");
    snprintf(reply, rsz, "ok: shadow=%d", g_shadow);
  } else if (strcmp(argv[0], "mirror") == 0 && argc >= 2) {
    if (strcmp(argv[1], "connect") == 0) {
      mirror_connect_manual();
      snprintf(reply, rsz, "ok: connect running");
    } else if (strcmp(argv[1], "disconnect") == 0) {
      mirror_disconnect();
      snprintf(reply, rsz, "ok");
    } else
      snprintf(reply, rsz, "err: mirror connect|disconnect");
  } else if (strcmp(argv[0], "version") == 0)
    snprintf(reply, rsz, "spacesd 0.1");
  else
    snprintf(reply, rsz, "err: unknown command '%s'", argv[0]);
}
