#include "mirror.h"
#include "autofocus.h"
#include "state.h"
#include "render.h"
#include "bar.h"
#include "ccm.h"
#include "file.h"
#include "skylight.h"
#include "yabai_ipc.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static uint64_t g_prev_vis[8] = {0};
static bool g_sync_scheduled = false;
static bool g_reconfig_pending = false;
static bool g_connecting = false;

#define UNLISTED UINT64_MAX
// left: where the first pass of a disconnect left the window, or 0, so that the second leaves alone what moved since.
struct mwin { uint32_t wid; char mirror[40]; char primary[40]; uint64_t left; };
static struct mwin g_mwins[MAX_WINDOWS];
static int g_nmwins = 0, g_nlogged = 0;

static int g_prev_ndisp = 0;
static int g_connect_tries = 0;
static int g_leftover_tries = 0;
static int g_connect_phase = 0; // 0 = settle (clean/pull), 1 = create
static int g_create_fails = 0;
static bool g_disc_repass = false;
static uint64_t g_reconfig_seq = 0;
static uint64_t g_connect_gen = 0;

#define ORPHAN_WAIT_MS 2000
static uint64_t g_orphan_sid = 0;
static bool g_orphan_busy = false;
static bool g_order_unknown = false; // a move may have reached only one display, so positions do not say who pairs

void mirror_init_displays(int ndisplays) { g_prev_ndisp = ndisplays; }
bool mirror_busy(void) { return g_connecting || g_reconfig_pending; }

static uint64_t space_with(uint32_t wid) {
  for (int w = 0; w < g_nwin; w++) if (g_win[w].wid == wid) return g_win[w].sid;
  return UNLISTED;
}

static void reconcile_stranded(bool disconnecting) {
  if (!settled_spaces() || !settled_windows()) return;
  for (int k = 0; k < g_nmwins; k++) {
    uint64_t left = g_mwins[k].left, on = space_with(g_mwins[k].wid);
    int cur = sp_by_sid(on);
    // macOS puts the window of a space that is gone on the pinned one.
    if (left && on != left && !(left == UNLISTED && cur >= 0 && g_sp[cur].mc <= PINNED)) continue;
    int mi = sp_by_uuid(g_mwins[k].mirror);
    int ti = (mi >= 0 && g_sp[mi].display == 2) ? mi : sp_by_uuid(g_mwins[k].primary);
    if (cur < 0 || ti < 0 || cur == ti) continue;
    move_window(g_mwins[k].wid, ti);
    logln("reconcile: window %u -> mc%d (%.8s)", g_mwins[k].wid, g_sp[ti].mc, g_sp[ti].uuid);
  }
  if (!disconnecting || g_nmwins == 0) return;
  usleep(120000); // for the moves to show
  settled_windows();
  for (int k = 0; k < g_nmwins; k++) g_mwins[k].left = space_with(g_mwins[k].wid);
}

// False if there is a file that cannot be read.
static bool read_pairs_file(char* buf, size_t cap) {
  FILE* f = fopen(g_pairs_path, "r");
  buf[f ? fread(buf, 1, cap - 1, f) : 0] = '\0';
  bool ok = f ? !ferror(f) : errno == ENOENT;
  int saved = errno;
  if (f) fclose(f);
  errno = saved;
  return ok;
}

static int load_pairs(struct space_pair* out) {
  char buf[8192];
  read_pairs_file(buf, sizeof(buf));
  return pairs_parse(buf, out, MAX_SPACES);
}

// Text that is there already is not written again; NULL writes it all the same, to find out if the file can be saved.
static bool save_pairs_file(const char* text) {
  char old[8192];
  bool known = read_pairs_file(old, sizeof(old));
  if (known && ((text && strcmp(text, old) == 0) || file_replace(g_pairs_path, text ? text : old))) return true;
  logln("mirror: cannot %s %s: %s", known ? "save" : "read", g_pairs_path, strerror(errno));
  return false;
}

bool mirrors_recordable(void) {
  if (save_pairs_file(NULL)) return true;
  logln("mirror: making no mirror, as it could not be recorded");
  return false;
}

static bool write_pairs(const struct space_pair* pairs, int n) {
  char buf[8192] = "";
  size_t off = 0;
  for (int k = 0; k < n; k++) pairs_append(buf, sizeof(buf), &off, pairs[k].mirror, pairs[k].primary);
  return save_pairs_file(buf);
}

int mirror_on_record(int p) {
  struct space_pair pairs[MAX_SPACES];
  return g_ndisplays < 2 ? -1 : recorded_mirror(g_sp, g_nsp, pairs, load_pairs(pairs), p);
}

void forget_windows_of(const char* mirror) {
  for (int k = 0; k < g_nmwins; k++)
    if (strcmp(g_mwins[k].mirror, mirror) == 0) g_mwins[k--] = g_mwins[--g_nmwins];
}

void mirrors_forget_named(void) {
  struct space_pair pairs[MAX_SPACES];
  int n = load_pairs(pairs), kept = 0;
  for (int k = 0; k < n; k++) {
    if (name_for_uuid(pairs[k].mirror)) forget_windows_of(pairs[k].mirror);
    else pairs[kept++] = pairs[k];
  }
  if (kept < n) write_pairs(pairs, kept);
}

bool mirrors_swapped(void) {
  struct space_pair pairs[MAX_SPACES];
  return pairs_swapped(g_sp, g_nsp, pairs, load_pairs(pairs));
}

void snapshot_mirror_windows(void) {
  // One list that lacks display 2 is no unplug; skipping on it would leave an old snapshot to put windows back by.
  if ((g_ndisplays < 2 && g_prev_ndisp < 2) || g_reconfig_pending) return;
  static struct sp before[MAX_SPACES];
  int nbefore = g_nsp, dbefore = g_ndisplays;
  memcpy(before, g_sp, sizeof(before));
  if (!settled_spaces()) {
    // No sync need follow a sweep, and until one does, alt+N would go by the unclear list.
    memcpy(g_sp, before, sizeof(before));
    g_nsp = nbefore;
    g_ndisplays = dbefore;
    return;
  }
  if (g_ndisplays < 2) return;
  struct space_pair pairs[MAX_SPACES];
  int npairs = load_pairs(pairs), n = 0;
  if (!rebuild_windows()) return; // the last good snapshot is what an unplug right after this goes by
  for (int w = 0; w < g_nwin && n < MAX_WINDOWS; w++) {
    if (g_win[w].sticky) continue;
    int si = sp_by_sid(g_win[w].sid);
    if (si < 0 || g_sp[si].display != 2 || g_sp[si].fullscreen) continue;
    // Only the record says whose mirror this is: by position, a user's space here would pass for another one's.
    const char* primary = "-";
    for (int k = 0; k < npairs; k++)
      if (strcmp(pairs[k].mirror, g_sp[si].uuid) == 0) primary = pairs[k].primary;
    g_mwins[n].wid = g_win[w].wid;
    g_mwins[n].left = 0;
    memcpy(g_mwins[n].mirror, g_sp[si].uuid, 40);
    snprintf(g_mwins[n].primary, sizeof(g_mwins[n].primary), "%s", primary);
    n++;
  }
  if (n != g_nlogged) logln("windows on display 2: %d", n);
  g_nmwins = g_nlogged = n;
}

void forget_mirror_window(uint32_t wid) {
  for (int k = 0; k < g_nmwins; k++)
    if (g_mwins[k].wid == wid) g_mwins[k--] = g_mwins[--g_nmwins];
}

static int find_orphan(void) {
  if (g_connecting || g_reconfig_pending || g_order_unknown || g_ndisplays < 2) return -1;
  int mirrors;
  if (count_workspaces(g_sp, g_nsp, &mirrors) >= mirrors) return -1;
  struct space_pair pairs[MAX_SPACES];
  return orphan_mirror(g_sp, g_nsp, pairs, load_pairs(pairs));
}

static void remove_orphan(uint64_t sid) {
  if (g_orphan_sid != sid) return;
  int o = -1;
  for (int t = 0; t < 4; t++) {
    if (t) usleep(50000);
    rebuild_spaces();
    o = find_orphan();
    if (o < 0 || g_sp[o].sid != sid) { g_orphan_sid = 0; return; }
  }
  char err[128] = "";
  int i = spare_space(sid, err, sizeof(err));
  if (i >= 0) {
    logln("sweep: destroying orphan mirror mc%d %.8s", g_sp[i].mc, g_sp[i].uuid);
    g_orphan_sid = 0;
    if (destroy_space(i, err, sizeof(err))) schedule_sync();
    else logln("sweep: %s", err);
    return;
  }
  logln("sweep: orphan mirror %.8s %s", g_sp[o].uuid, err);
  g_orphan_busy = win_on_sid(sid) > 0;
  if (!g_orphan_busy && !name_for_uuid(g_sp[o].uuid)) { g_orphan_sid = 0; return; } // unclear for now, so look again
  // Spaces pair by position, so an orphan that stays must not come before the mirrors in use.
  i = sp_by_sid(sid);
  int last = last_space_on(g_sp, g_nsp, 2);
  if (i >= 0 && last >= 0 && last != i && !reorder_space(i, last, err, sizeof(err))) logln("sweep: %s", err);
}

// A mirror whose recorded workspace is gone. It must still be so after a pause: lists are incomplete in transitions.
static void sweep_orphan_mirrors(void) {
  int o = find_orphan();
  if (o < 0) { g_orphan_sid = 0; return; }
  uint64_t sid = g_sp[o].sid;
  if (g_orphan_sid == sid && !(g_orphan_busy && win_on_sid(sid) == 0)) return;
  g_orphan_sid = sid;
  g_orphan_busy = false;
  spacesd_after_ms(ORPHAN_WAIT_MS, ^{ remove_orphan(sid); });
}

// Instant display-content switch on the far display via SA 0x02 (focus-free).
static void mirror_check(void) {
  int d1 = visible_on_display(1), d2 = visible_on_display(2);
  if (d1 < 0 || d2 < 0) return;
  // A resync must not throw a fullscreen window off the other display; cmd_focus switches both by itself.
  if (g_sp[d1].fullscreen || g_sp[d2].fullscreen) return;
  if (g_sp[d1].pair == d2) return;

  uint64_t active = SLSGetActiveSpace(g_cid);
  int ai = sp_by_sid(active);
  int near_display = ai >= 0 ? g_sp[ai].display : 1;
  int near = (near_display == 1) ? d1 : d2;
  if (g_sp[near].pair < 0) return;
  struct sp* far_target = &g_sp[g_sp[near].pair];

  logln("mirror: d%d -> mc%d (sa instant)", near_display == 1 ? 2 : 1,
        far_target->mc);
  if (!yabai_sa_space_switch(far_target->sid))
    logln("mirror: sa switch failed (scripting addition down?)");
}

static struct space_pair pair_of(int primary) {
  struct space_pair p;
  memcpy(p.mirror, g_sp[g_sp[primary].pair].uuid, sizeof(p.mirror));
  memcpy(p.primary, g_sp[primary].uuid, sizeof(p.primary));
  return p;
}

// Pairs are by position, so they are recorded only while every workspace has its mirror and no mirror is a user's space;
// otherwise the last good record stays, which is what identifies a mirror later. -1 if the record is to stay as it is.
static int pairs_to_record(struct space_pair* pairs) {
  if (g_ndisplays < 2 || g_connecting || g_reconfig_pending || g_order_unknown || !spaces_sound(g_sp, g_nsp)) return -1;
  int n = load_pairs(pairs), kept = 0, mirrors;
  if (pairs_swapped(g_sp, g_nsp, pairs, n)) return -1;
  if (count_workspaces(g_sp, g_nsp, &mirrors) != mirrors) {
    // A mirror the user dragged to display 1 is a workspace from then on.
    for (int k = 0; k < n; k++) {
      int m = sp_by_uuid(pairs[k].mirror);
      if (g_prev_ndisp < 2 || m < 0 || g_sp[m].display != 1) pairs[kept++] = pairs[k];
    }
    return kept < n ? kept : -1;
  }
  if (!names_known()) return -1;
  for (int i = 0; i < g_nsp; i++)
    if (g_sp[i].display == 2 && name_for_uuid(g_sp[i].uuid)) return -1;
  int m = 0;
  bool same = true;
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].display != 1 || g_sp[i].pair < 0) continue;
    struct space_pair p = pair_of(i);
    same = same && m < n && strcmp(p.mirror, pairs[m].mirror) == 0 && strcmp(p.primary, pairs[m].primary) == 0;
    pairs[m++] = p;
  }
  return same && m == n ? -1 : m;
}

void mirrors_persist(void) {
  struct space_pair pairs[MAX_SPACES];
  if (pairs_to_record(pairs) < 0 || !settled_spaces()) return;
  int n = pairs_to_record(pairs);
  if (n < 0) return;
  write_pairs(pairs, n);
  snapshot_mirror_windows(); // it holds each mirror's recorded workspace
}

static void repair_mirror_order(int tries) {
  if (mirror_busy() || !settled_spaces()) {
    spacesd_after_ms(1000, ^{ repair_mirror_order(tries); });
    return;
  }
  if (g_ndisplays < 2) { g_order_unknown = false; return; }
  if (yabai_display_count() < 2) {
    // Each question to a hung yabai blocks this queue for its whole timeout.
    spacesd_after_ms(tries < 3 ? 3000 : 60000, ^{ repair_mirror_order(tries + 1); });
    return;
  }
  struct space_pair pairs[MAX_SPACES];
  int from, to;
  if (misplaced_mirror(g_sp, g_nsp, pairs, load_pairs(pairs), &from, &to)) {
    char err[128] = "";
    logln("mirror order: moving mc%d to mc%d", g_sp[from].mc, g_sp[to].mc);
    if (!reorder_space(from, to, err, sizeof(err))) logln("mirror order: %s", err);
    spacesd_after_ms(tries < 60 ? 300 : 60000, ^{ repair_mirror_order(tries + 1); });
    return;
  }
  g_order_unknown = false;
  full_resync("mirror order");
  mirrors_persist();
}

void mirror_order_unknown(void) {
  if (g_ndisplays < 2 || g_order_unknown) return;
  g_order_unknown = true;
  spacesd_after_ms(300, ^{ repair_mirror_order(0); });
}

void sync_now(void) {
  if (!rebuild_spaces() && !settled_spaces()) return;
  theater_sync_spaces();
  logln("sync");
  uint64_t vis[8] = {0};
  for (int d = 1; d <= g_ndisplays && d < 8; d++) {
    int i = visible_on_display(d);
    vis[d] = i >= 0 ? g_sp[i].sid : 0;
  }
  bool changed = memcmp(vis, g_prev_vis, sizeof(vis)) != 0;
  if (changed) g_gen++;
  memcpy(g_prev_vis, vis, sizeof(vis));

  render(false);
  mirrors_persist();

  if (changed) autofocus_space_sync();
  if (changed && g_ndisplays >= 2) mirror_check();
  snapshot_mirror_windows();
  sweep_orphan_mirrors();
}

void schedule_sync(void) {
  if (g_sync_scheduled) return;
  g_sync_scheduled = true;
  spacesd_after_ms(0, ^{
    g_sync_scheduled = false;
    sync_now();
  });
}

void full_resync(const char* why) {
  logln("full resync (%s)", why);
  rebuild_spaces();
  theater_sync_spaces();
  rebuild_windows();
  ccm_sync();
  g_nccm = ccm_load(g_ccm_path, g_ccm, MAX_CCM);
  refresh_badges();
  render_reset();
  uint64_t vis[8] = {0};
  for (int d = 1; d <= g_ndisplays && d < 8; d++) {
    int i = visible_on_display(d);
    vis[d] = i >= 0 ? g_sp[i].sid : 0;
  }
  memcpy(g_prev_vis, vis, sizeof(vis));
  render(true);
  // Trigger sketchybar's space_change so space items recompute display affinity.
  if (!g_shadow) {
    bar_msg_begin();
    bar_msg_argf("--trigger");
    bar_msg_argf("space_change");
    bar_msg_flush();
  }
  papp_reset();
  papp_poll();
  autofocus_space_sync();
  if (g_ndisplays >= 2) mirror_check();
  snapshot_mirror_windows();
  sweep_orphan_mirrors();
}

// The pair file is not rewritten until a connect is done, so mirrors are added to it as they come: an unplug before
// then still finds them and removes them.
static bool remember_mirror(struct space_pair p) {
  struct space_pair pairs[MAX_SPACES + 1];
  int n = load_pairs(pairs);
  for (int k = 0; k < n; k++)
    if (strcmp(pairs[k].mirror, p.mirror) == 0) return true;
  pairs[n++] = p;
  return write_pairs(pairs, n);
}

// For a mirror that is, or is about to be, D2's last space. A primary taken from positions that do not say who pairs
// would hide that the displays have traded places, or have the order repair go by it.
static bool remember_new_mirror(const char* uuid) {
  struct space_pair p = {.primary = "-"};
  bool pairs_known = settled_spaces() && !g_order_unknown && !mirrors_swapped();
  for (int i = 0; pairs_known && i < g_nsp; i++)
    if (g_sp[i].display == 1 && g_sp[i].pair >= 0) p = pair_of(i);
  memcpy(p.mirror, uuid, sizeof(p.mirror));
  return remember_mirror(p);
}

static void destroy_new_space(uint64_t sid, const char* why) {
  char err[128] = "";
  logln("mirror: destroying the new space, as it is %s", why);
  int i = spare_space(sid, err, sizeof(err));
  if (i < 0 || !destroy_space(i, err, sizeof(err))) logln("mirror: new space: %s", err);
}

bool mirror_record_new(const struct sp* made) {
  if (remember_new_mirror(made->uuid)) return true;
  destroy_new_space(made->sid, "not on record");
  return false;
}

void mirrors_remember(void) {
  if (g_order_unknown || !names_known() || !settled_spaces() || g_ndisplays < 2 || mirrors_swapped()) return;
  struct space_pair pairs[MAX_SPACES], found[MAX_SPACES];
  int n = load_pairs(pairs), nfound = 0;
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].display != 2 || g_sp[i].pair < 0) continue;
    int k = 0;
    while (k < n && strcmp(pairs[k].mirror, g_sp[i].uuid) != 0) k++;
    if (k == n) found[nfound++] = pair_of(g_sp[i].pair);
  }
  for (int k = 0; k < nfound; k++) {
    // With windows or a name it may be a space the user put there.
    char why[128];
    int i = sp_by_uuid(found[k].mirror);
    if (i >= 0 && spare_space(g_sp[i].sid, why, sizeof(why)) >= 0) remember_mirror(found[k]);
  }
}

static bool create_d2_space_at_end(void) {
  struct sid_set seen;
  snapshot_spaces(&seen);
  char err[128] = "";
  if (!yabai_cmdf(err, sizeof(err), "space --create")) {
    logln("mirror connect: create failed: %s", err);
    return false;
  }
  int nu = wait_new_space(&seen);
  if (nu < 0) { logln("mirror connect: new space not found"); return false; }
  struct sp made = g_sp[nu];
  if (made.display != 2) {
    if (!carry_space(nu, 2, err, sizeof(err))) logln("mirror connect: move to d2 failed: %s", err);
    wait_rebuild();
    nu = find_space(made.sid);
  }
  if (nu < 0) return false;
  if (g_sp[nu].display != 2) {
    // yabai may still carry out a command it did not answer; recorded, the space is cleaned up once yabai answers.
    if (yabai_silent()) remember_new_mirror(made.uuid);
    else destroy_new_space(made.sid, "not on display 2");
    return false;
  }
  if (!mirror_record_new(&made)) return false;
  nu = find_space(made.sid);
  int last = last_space_on(g_sp, g_nsp, 2);
  if (nu >= 0 && last >= 0 && last != nu &&!reorder_space(nu, last, err, sizeof(err))) logln("mirror connect: %s", err);
  return true;
}

static int user_space_on_d2(void) {
  struct space_pair known[MAX_SPACES];
  int nk = load_pairs(known);
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].display != 2 || g_sp[i].fullscreen) continue;
    if (name_for_uuid(g_sp[i].uuid)) return i;
    bool mirror = false;
    for (int k = 0; k < nk; k++)
      if (strcmp(known[k].mirror, g_sp[i].uuid) == 0) mirror = true;
    // One answer about its windows can be empty by mistake.
    for (int t = 0; t < 2 && !mirror; t++) {
      if (t) usleep(SETTLE_US);
      rebuild_windows();
      if (win_on_sid(g_sp[i].sid) > 0) return i;
    }
  }
  return -1;
}

static void mirror_connect_step(void);
static void schedule_connect_step(int ms) {
  uint64_t gen = g_connect_gen;
  spacesd_after_ms(ms, ^{ if (gen == g_connect_gen) mirror_connect_step(); });
}

static void end_connect(const char* why) {
  g_connect_gen++;
  g_leftover_tries = 0;
  g_connect_phase = 0;
  g_create_fails = 0;
  g_connecting = false;
  if (why) full_resync(why);
}

static void mirror_connect_step(void) {
  g_connecting = true;
  bool settled = settled_spaces();
  if (g_connect_tries++ > 120) {
    logln("mirror connect: gave up");
    end_connect("connect-gaveup");
    return;
  }
  if (!settled || g_ndisplays < 2) { schedule_connect_step(500); return; }

  int ydc = yabai_display_count();
  if (ydc < 2) {
    logln("mirror connect: waiting for yabai (%d displays)", ydc);
    schedule_connect_step(500);
    return;
  }

  struct space_pair pairs[MAX_SPACES];
  int npairs = load_pairs(pairs);
  if (pairs_swapped(g_sp, g_nsp, pairs, npairs)) {
    logln("mirror connect: the displays have traded places, leaving every space as it is");
    end_connect("displays swapped");
    return;
  }
  for (int k = 0; k < npairs; k++) {
    int mi = sp_by_uuid(pairs[k].mirror), pi = sp_by_uuid(pairs[k].primary);
    if (mi < 0 || g_sp[mi].display != 1 || name_for_uuid(pairs[k].mirror)) continue;
    if (pi >= 0 && g_sp[pi].display == 2) continue; // the user made these two trade places
    char err[128] = "";
    uint64_t sid = g_sp[mi].sid;
    if (pi >= 0 && settled_windows()) {
      for (int w = 0; w < g_nwin; w++)
        if (g_win[w].sid == sid && !g_win[w].sticky) move_window(g_win[w].wid, pi);
    }
    mi = spare_space(sid, err, sizeof(err));
    if (mi >= 0) logln("mirror connect: cleaning leftover mirror mc%d", g_sp[mi].mc);
    if (mi >= 0 && destroy_space(mi, err, sizeof(err))) {
      schedule_connect_step(250);
      return;
    }
    logln("mirror connect: leftover mirror %.8s: %s", pairs[k].mirror, err);
    // One that cannot be emptied becomes a workspace like any other instead of holding up the connect.
    if (g_leftover_tries++ < 10 || !settled_spaces()) { schedule_connect_step(500); return; }
  }

  if (!mirrors_recordable()) {
    end_connect("connect-abort");
    return;
  }

  int d1 = 0, d2 = 0;
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].fullscreen) continue;
    if (g_sp[i].display == 1) d1++;
    if (g_sp[i].display == 2) d2++;
  }
  // Phase-gated so created mirrors are never pulled back to D1.
  if (g_connect_phase == 0 && d2 > 1) {
    int pull = user_space_on_d2();
    if (pull >= 0) {
      char err[128] = "";
      logln("mirror connect: pulling d2 mc%d home (d2=%d)", g_sp[pull].mc, d2);
      if (!carry_space(pull, 1, err, sizeof(err))) logln("mirror connect: pull failed: %s", err);
      schedule_connect_step(250);
      return;
    }
  }
  // Counted anew each step, because alt+n and alt+w work during a connect.
  int need = d1 - PINNED;
  if (need > 16) {
    logln("mirror connect: need=%d exceeds sanity cap, aborting", need);
    end_connect("connect-abort");
    return;
  }
  g_connect_phase = 1;
  mirrors_remember();
  if (d2 < need) {
    logln("mirror connect: creating mirror %d/%d", d2 + 1, need);
    if (!create_d2_space_at_end() && ++g_create_fails >= 5) {
      logln("mirror connect: %d consecutive create failures, aborting", g_create_fails);
      end_connect("connect-abort");
      return;
    }
    schedule_connect_step(300);
    return;
  }
  logln("mirror connect: complete (%d pairs)", need);
  end_connect("mirror connect");
  mirrors_persist();
}

static void log_layout(const char* tag) {
  rebuild_spaces();
  rebuild_windows();
  for (int i = 0; i < g_nsp; i++)
    logln("layout[%s] mc=%d d%d %.8s win=%d", tag, g_sp[i].mc, g_sp[i].display,
          g_sp[i].uuid, win_on_sid(g_sp[i].sid));
}

void mirror_disconnect(void) {
  end_connect(NULL);
  struct space_pair pairs[MAX_SPACES];
  int npairs = load_pairs(pairs);
  if (npairs == 0) {
    logln("mirror disconnect: no pairs recorded, leaving spaces");
    g_nmwins = 0;
    full_resync("disconnect");
    return;
  }
  bool unplugged = g_ndisplays < 2; // before the list is read again, as the display may be back
  log_layout("disc-before");
  char err[128] = "";
  int destroyed = 0, deferred = 0, nkeep = 0;
  for (int k = 0; k < npairs; k++) {
    struct space_pair pair = pairs[k];
    const char *m = pair.mirror, *pr = pair.primary;
    // Plugged in again meanwhile, so the mirrors are needed.
    if (sp_by_uuid(m) < 0 || (unplugged && g_ndisplays >= 2)) {
      deferred++;
      pairs[nkeep++] = pair;
      continue;
    }
    if (name_for_uuid(m)) {
      logln("mirror disconnect: %.8s has a name, keeping it as a workspace", m);
      forget_windows_of(m);
      continue;
    }
    for (int pass = 0; pass < 6; pass++) {
      if (!settled_windows()) break;
      int mi = sp_by_uuid(m), pi = sp_by_uuid(pr);
      if (mi < 0 || pi < 0) break;
      uint64_t msid = g_sp[mi].sid;
      int moved = 0;
      for (int w = 0; w < g_nwin; w++) {
        if (g_win[w].sid == msid && !g_win[w].sticky) {
          move_window(g_win[w].wid, pi);
          moved++;
        }
      }
      if (!moved) break;
      wait_rebuild();
    }
    int mi = sp_by_uuid(m);
    if (mi >= 0) mi = spare_space(g_sp[mi].sid, err, sizeof(err));
    else snprintf(err, sizeof(err), "not listed");
    if (mi >= 0 && unplugged && g_ndisplays >= 2) {
      snprintf(err, sizeof(err), "kept: the second display is back");
      mi = -1;
    }
    if (mi < 0) {
      logln("mirror disconnect: %.8s %s, deferring", m, err);
      deferred++;
      pairs[nkeep++] = pair;
      continue;
    }
    if (destroy_space(mi, err, sizeof(err))) {
      destroyed++;
    } else {
      logln("mirror disconnect: destroy failed: %s", err);
      deferred++;
      pairs[nkeep++] = pair;
    }
  }
  write_pairs(pairs, nkeep);
  logln("mirror disconnect: destroyed %d, deferred %d", destroyed, deferred);
  log_layout("disc-after");
  reconcile_stranded(true);
  g_nlogged = 0;
  if (deferred > 0 && !g_disc_repass) {
    g_disc_repass = true;
    spacesd_after_ms(2500, ^{
      if (settled_spaces() && g_ndisplays < 2 && !mirror_busy()) mirror_disconnect();
      g_disc_repass = false;
    });
  } else {
    g_nmwins = 0; // from here on windows are where the user puts them, also at the next unplug
  }
  full_resync("mirror disconnect");
}

static void start_connect(const char* why) {
  if (g_connecting) { logln("%s: connect already running", why); return; }
  logln("%s: starting mirror connect", why);
  mirror_connect_manual();
}

void mirror_connect_manual(void) {
  end_connect(NULL);
  g_connect_tries = 0;
  mirror_connect_step();
}

// Trailing 1.5s debounce coalesces display cable/power-on flaps into one decision.
static void displays_changed(uint64_t seq) {
  spacesd_after_ms(1500, ^{
    if (seq != g_reconfig_seq) return;
    if (!settled_spaces()) { displays_changed(seq); return; }
    g_reconfig_pending = false;
    int ndisplays = g_ndisplays; // the steps below read the list again, one answer at a time
    if (ndisplays < 2 && g_prev_ndisp >= 2) {
      logln("display removed: starting mirror disconnect");
      mirror_disconnect();
    } else if (ndisplays >= 2) {
      if (g_prev_ndisp >= 2) reconcile_stranded(false);
      start_connect(g_prev_ndisp < 2 ? "display connected"
                                     : "display reconfigured");
    } else {
      full_resync("display reconfig");
    }
    g_prev_ndisp = ndisplays;
  });
}

void on_display_reconfig(CGDirectDisplayID did,
                         CGDisplayChangeSummaryFlags flags,
                         void* user) {
  (void)did; (void)flags; (void)user;
  g_reconfig_pending = true;
  displays_changed(++g_reconfig_seq);
}
