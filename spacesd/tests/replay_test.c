// Offline deterministic event-replay tests for spacesd's mirror.c and render.c.
// Links the real production state machines against a virtual clock, display/space/window
// model, and bar message recorder — compiled under ASan + UBSan without SkyLight.
#include <Block.h>
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/autofocus.h"
#include "../src/bar.h"
#include "../src/ccm.h"
#include "../src/colors.h"
#include "../src/config.h"
#include "../src/mirror.h"
#include "../src/model.h"
#include "../src/papp.h"
#include "../src/reload.h"
#include "../src/render.h"
#include "../src/skylight.h"
#include "../src/state.h"
#include "../src/workspace.h"
#include "../src/yabai_ipc.h"

// ---- Shared daemon globals expected by mirror.c and render.c ----
int g_cid = 1;
struct kuukan_config g_cfg;
char g_names_path[512];
char g_old_names_path[512];
char g_sock_path[512];
char g_ccm_path[512];
char g_pairs_path[512];
bool g_shadow = false;

struct sp g_sp[MAX_SPACES];
int g_nsp = 0;
int g_ndisplays = 1;

struct win g_win[MAX_WINDOWS];
int g_nwin = 0;

struct name_entry g_names[MAX_NAMES];
int g_nnames = 0;

struct ccm_session g_ccm[MAX_CCM];
int g_nccm = 0;

struct badge g_badges[8];
int g_nbadges = 0;

struct theater_entry g_theater[MAX_SPACES];
int g_ntheater = 0;
uint64_t g_theater_gen = 0;

uint64_t g_gen = 0;
uint64_t g_app_gen = 0;

// ---- Virtual clock & timer queue ----
struct timer_entry {
  uint64_t due_ms;
  uint64_t seq;
  void (^block)(void);
};

static uint64_t v_now_ms = 0;
static uint64_t v_timer_seq = 0;
static struct timer_entry v_timers[128];
static int v_ntimers = 0;

void spacesd_after_ms(int ms, void (^block)(void)) {
  assert(v_ntimers < (int)(sizeof(v_timers) / sizeof(v_timers[0])));
  v_timers[v_ntimers].due_ms = v_now_ms + (uint64_t)(ms > 0 ? ms : 0);
  v_timers[v_ntimers].seq = ++v_timer_seq;
  v_timers[v_ntimers].block = Block_copy(block);
  v_ntimers++;
}

static void clock_clear(void) {
  for (int i = 0; i < v_ntimers; i++) Block_release(v_timers[i].block);
  v_ntimers = 0;
  v_now_ms = 0;
  v_timer_seq = 0;
}

static void clock_advance(uint64_t delta_ms) {
  uint64_t target = v_now_ms + delta_ms;
  for (int guard = 0; guard < 1000; guard++) {
    int best = -1;
    for (int i = 0; i < v_ntimers; i++) {
      if (v_timers[i].due_ms > target) continue;
      if (best < 0 || v_timers[i].due_ms < v_timers[best].due_ms
          || (v_timers[i].due_ms == v_timers[best].due_ms
              && v_timers[i].seq < v_timers[best].seq)) {
        best = i;
      }
    }
    if (best < 0) break;
    v_now_ms = v_timers[best].due_ms;
    void (^blk)(void) = v_timers[best].block;
    v_timers[best] = v_timers[--v_ntimers];
    blk();
    Block_release(blk);
  }
  v_now_ms = target;
}

// ---- Virtual macOS / yabai / SketchyBar world ----
static uint64_t v_active_sid = 0;
static uint64_t v_next_sid = 100;
static int v_yabai_disp_override = -1; // >=0 overrides display count; -1 mirrors g_ndisplays
static int v_yabai_lag_ticks = 0;      // counts down returning 1 before real display count
static bool v_block_window_moves = false;

static uint64_t v_sa_switches[32];
static int v_nsa_switches = 0;
static int v_destroys = 0;
static char v_destroyed_uuids[32][40];
static int v_moves = 0;

// Virtual frontmost app + AX focus recorder for autofocus replay tests.
static pid_t v_front_pid = 0;
static bool v_front_alive = true;
static bool v_ax_trusted = true;
static pid_t v_watched_pid = 0;
static int v_ax_watch_lag = 0;
static uint32_t v_reject_wid = 0;
static uint32_t v_ax_focus_wids[32];
static pid_t v_ax_focus_pids[32];
static int v_nax_focus = 0;

// Fake bar wire recorder
static char v_bar_cur[8192];
static size_t v_bar_len = 0;
static int v_bar_argc = 0;
static bool v_bar_fail = false;
static char v_bar_flushed[32][4096];
static int v_nbar_flushed = 0;

static void bar_record_clear(void) {
  v_bar_len = 0;
  v_bar_argc = 0;
  v_nbar_flushed = 0;
}

void bar_msg_begin(void) { v_bar_len = 0; v_bar_argc = 0; }

void bar_msg_argf(const char* fmt, ...) {
  char tmp[1024];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  size_t need = (size_t)n + 1;
  if (v_bar_len + need > sizeof(v_bar_cur)) return;
  memcpy(v_bar_cur + v_bar_len, tmp, need);
  v_bar_len += need;
  v_bar_argc++;
}

int bar_msg_count(void) { return v_bar_argc; }

int bar_msg_snapshot(char* out, int cap) {
  if (cap <= 0) return 0;
  size_t n = v_bar_len < (size_t)(cap - 1) ? v_bar_len : (size_t)(cap - 1);
  memcpy(out, v_bar_cur, n);
  out[n] = '\0';
  return (int)n;
}

bool bar_msg_flush(void) {
  if (v_bar_fail) {
    v_bar_len = 0;
    v_bar_argc = 0;
    return false;
  }
  if (v_bar_argc > 0 && v_nbar_flushed < 32) {
    size_t n = v_bar_len < 4095 ? v_bar_len : 4095;
    for (size_t i = 0; i < n; i++)
      v_bar_flushed[v_nbar_flushed][i] = v_bar_cur[i] ? v_bar_cur[i] : ' ';
    v_bar_flushed[v_nbar_flushed][n] = '\0';
    v_nbar_flushed++;
  }
  v_bar_len = 0;
  v_bar_argc = 0;
  return true;
}

static bool bar_flushed_contains(const char* needle) {
  for (int i = 0; i < v_nbar_flushed; i++)
    if (strstr(v_bar_flushed[i], needle)) return true;
  return false;
}

// Re-index mc sequentially across displays (D1 first, then D2) and recompute pairs.
static void world_reindex(void) {
  struct sp sorted[MAX_SPACES];
  int k = 0;
  for (int d = 1; d <= 2; d++) {
    for (int i = 0; i < g_nsp; i++) {
      if (g_sp[i].display == d) sorted[k++] = g_sp[i];
    }
  }
  g_nsp = k;
  for (int i = 0; i < g_nsp; i++) {
    g_sp[i] = sorted[i];
    g_sp[i].mc = i + 1;
  }
  pair_spaces(g_sp, g_nsp, g_ndisplays);
}

static int world_add_space(int display, const char* uuid, bool visible) {
  assert(g_nsp < MAX_SPACES);
  struct sp* s = &g_sp[g_nsp++];
  memset(s, 0, sizeof(*s));
  s->sid = ++v_next_sid;
  snprintf(s->uuid, sizeof(s->uuid), "%s", uuid);
  s->display = display;
  s->visible = visible;
  s->pair = -1;
  world_reindex();
  return sp_by_uuid(uuid);
}

static void world_add_win_pid(uint32_t wid, uint64_t sid, pid_t pid) {
  assert(g_nwin < MAX_WINDOWS);
  g_win[g_nwin].wid = wid;
  g_win[g_nwin].sid = sid;
  g_win[g_nwin].pid = pid;
  g_nwin++;
}

static void world_add_win(uint32_t wid, uint64_t sid) {
  world_add_win_pid(wid, sid, 1000);
}

static void world_remove_win(uint32_t wid) {
  for (int i = 0; i < g_nwin; i++) {
    if (g_win[i].wid == wid) {
      for (int k = i; k + 1 < g_nwin; k++) g_win[k] = g_win[k + 1];
      g_nwin--;
      return;
    }
  }
}

static void world_set_visible(int display, const char* uuid) {
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].display == display)
      g_sp[i].visible = (strcmp(g_sp[i].uuid, uuid) == 0);
  }
}

static void world_reset(const char* pairs_file) {
  clock_clear();
  bar_record_clear();
  v_bar_fail = false;
  config_init_defaults(&g_cfg, "/Users/test");
  g_cfg.npapps = 0; // disable background GCD Dock polling during synchronous replay
  g_ccm_path[0] = '\0';
  snprintf(g_pairs_path, sizeof(g_pairs_path), "%s", pairs_file);
  unlink(g_pairs_path);
  g_shadow = false;
  g_nsp = 0;
  g_ndisplays = 1;
  g_nwin = 0;
  g_nnames = 0;
  g_nccm = 0;
  g_nbadges = 0;
  g_ntheater = 0;
  g_theater_gen = 0;
  g_gen = 0;
  v_active_sid = 0;
  v_next_sid = 100;
  v_yabai_disp_override = -1;
  v_yabai_lag_ticks = 0;
  v_block_window_moves = false;
  v_nsa_switches = 0;
  v_destroys = 0;
  v_moves = 0;
  v_front_pid = 0;
  v_front_alive = true;
  v_ax_trusted = true;
  v_watched_pid = 0;
  v_ax_watch_lag = 0;
  v_reject_wid = 0;
  v_nax_focus = 0;
  g_app_gen = 0;
  render_reset();
  mirror_init_displays(1);
  autofocus_init();
}

// ---- Stubs for state.h / skylight.h / yabai_ipc.h ----
void logln(const char* fmt, ...) { (void)fmt; }

int sp_by_sid(uint64_t sid) {
  for (int i = 0; i < g_nsp; i++) if (g_sp[i].sid == sid) return i;
  return -1;
}
int sp_by_mc(int mc) {
  for (int i = 0; i < g_nsp; i++) if (g_sp[i].mc == mc) return i;
  return -1;
}
int sp_by_uuid(const char* uuid) {
  for (int i = 0; i < g_nsp; i++) if (strcmp(g_sp[i].uuid, uuid) == 0) return i;
  return -1;
}
int win_on_sid(uint64_t sid) {
  int n = 0;
  for (int i = 0; i < g_nwin; i++) if (g_win[i].sid == sid) n++;
  return n;
}
int visible_on_display(int display) {
  for (int i = 0; i < g_nsp; i++)
    if (g_sp[i].display == display && g_sp[i].visible) return i;
  return -1;
}

bool rebuild_spaces(void) { world_reindex(); return true; }
bool names_known(void) { return true; }
bool settled_spaces(void) { world_reindex(); return spaces_sound(g_sp, g_nsp); }
bool rebuild_windows(void) { return true; }
bool settled_windows(void) { return true; }
void wait_rebuild(void) { world_reindex(); }
int find_space(uint64_t sid) { return sp_by_sid(sid); }
void snapshot_spaces(struct sid_set* seen) { seen->n = 0; sid_set_add(seen, g_sp, g_nsp); }
int wait_new_space(const struct sid_set* seen) { return find_new_space_in(g_sp, g_nsp, seen); }
int spare_space(uint64_t sid, char* why, size_t whysz) {
  int i = sp_by_sid(sid);
  if (i >= 0 && !name_for_uuid(g_sp[i].uuid) && win_on_sid(sid) == 0) return i;
  snprintf(why, whysz, "kept");
  return -1;
}
bool reorder_space(int i, int to, char* err, size_t errsz) {
  return yabai_cmdf(err, errsz, "space %d --move %d", g_sp[i].mc, g_sp[to].mc);
}
bool carry_space(int i, int display, char* err, size_t errsz) {
  return yabai_cmdf(err, errsz, "space %d --display %d", g_sp[i].mc, display);
}
bool yabai_silent(void) { return false; }

bool destroy_space(int i, char* err, size_t errsz) {
  (void)err; (void)errsz;
  if (i < 0 || i >= g_nsp) return false;
  if (v_destroys < 32)
    snprintf(v_destroyed_uuids[v_destroys], 40, "%s", g_sp[i].uuid);
  v_destroys++;
  for (int k = i; k + 1 < g_nsp; k++) g_sp[k] = g_sp[k + 1];
  g_nsp--;
  world_reindex();
  return true;
}

void move_window(uint32_t wid, int i) {
  if (v_block_window_moves || i < 0 || i >= g_nsp) return;
  for (int w = 0; w < g_nwin; w++) {
    if (g_win[w].wid == wid) {
      g_win[w].sid = g_sp[i].sid;
      v_moves++;
      return;
    }
  }
}

bool yabai_agrees(int i) { return i >= 0 && i < g_nsp; }

const char* name_for_uuid(const char* uuid) {
  for (int i = 0; i < g_nnames; i++)
    if (strcmp(g_names[i].uuid, uuid) == 0) return g_names[i].name;
  return NULL;
}
bool names_set(const char* uuid, const char* name) {
  assert(g_nnames < MAX_NAMES);
  snprintf(g_names[g_nnames].uuid, sizeof(g_names[g_nnames].uuid), "%s", uuid);
  snprintf(g_names[g_nnames].name, sizeof(g_names[g_nnames].name), "%s", name);
  g_nnames++;
  return true;
}
void names_load_or_migrate(void) {}
bool app_is_running(const char* app) { (void)app; return false; }
const char* badge_for_app(const char* app) { (void)app; return ""; }
void refresh_badges(void) {}
void theater_sync_spaces(void) {
  int i = 0;
  while (i < g_ntheater) {
    if (sp_by_uuid(g_theater[i].uuid) < 0) {
      for (int k = i; k + 1 < g_ntheater; k++) g_theater[k] = g_theater[k + 1];
      g_ntheater--;
      continue;
    }
    i++;
  }
}

uint64_t SLSGetActiveSpace(int cid) { (void)cid; return v_active_sid; }
int sls_dock_badges(struct dock_badge* out, int max) { (void)out; (void)max; return 0; }
bool sls_ax_trusted(void) { return v_ax_trusted; }

int sls_space_windows_zorder(uint64_t sid, pid_t front_pid, pid_t self_pid,
                             struct zwin* out, int cap) {
  int n = 0;
  for (int i = 0; i < g_nwin && n < cap; i++) {
    if (g_win[i].sid != sid || g_win[i].pid == self_pid) continue;
    out[n].wid = g_win[i].wid;
    out[n].pid = g_win[i].pid;
    out[n].is_front = (g_win[i].pid == front_pid);
    n++;
  }
  return n;
}

bool sls_ax_watch_pid(pid_t pid, sls_ax_win_cb cb) {
  (void)cb;
  if (v_ax_watch_lag > 0) {
    v_ax_watch_lag--;
    return false;
  }
  v_watched_pid = pid;
  return true;
}

void sls_ax_unwatch(void) { v_watched_pid = 0; }

bool sls_window_ax_focus_visible(pid_t pid, uint32_t wid) {
  if (!v_ax_trusted || wid == v_reject_wid) return false;
  if (v_nax_focus < 32) {
    v_ax_focus_pids[v_nax_focus] = pid;
    v_ax_focus_wids[v_nax_focus] = wid;
    v_nax_focus++;
  }
  v_front_pid = pid;
  return true;
}

pid_t workspace_frontmost_pid(void) { return v_front_pid; }
bool workspace_app_is_active_alive(pid_t pid) {
  return pid > 0 && pid == v_front_pid && v_front_alive;
}

bool yabai_sa_space_switch(uint64_t sid) {
  if (v_nsa_switches < 32) v_sa_switches[v_nsa_switches++] = sid;
  int i = sp_by_sid(sid);
  if (i >= 0) world_set_visible(g_sp[i].display, g_sp[i].uuid);
  return true;
}

int yabai_display_count(void) {
  if (v_yabai_lag_ticks > 0) {
    v_yabai_lag_ticks--;
    return 1;
  }
  return v_yabai_disp_override >= 0 ? v_yabai_disp_override : g_ndisplays;
}

bool yabai_cmdf(char* err, size_t errsz, const char* fmt, ...) {
  (void)err; (void)errsz;
  char cmd[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(cmd, sizeof(cmd), fmt, ap);
  va_end(ap);

  if (strcmp(cmd, "space --create") == 0) {
    char u[40];
    snprintf(u, sizeof(u), "created-%llu", (unsigned long long)(v_next_sid + 1));
    world_add_space(1, u, false);
    return true;
  }
  int mc = 0, arg = 0;
  if (sscanf(cmd, "space %d --display %d", &mc, &arg) == 2) {
    int i = sp_by_mc(mc);
    if (i < 0) return false;
    g_sp[i].display = arg;
    world_reindex();
    return true;
  }
  if (sscanf(cmd, "space %d --move %d", &mc, &arg) == 2) {
    int from = sp_by_mc(mc), to = sp_by_mc(arg);
    if (from < 0 || to < 0) return false;
    struct sp tmp = g_sp[from];
    if (from < to) {
      for (int k = from; k < to; k++) g_sp[k] = g_sp[k + 1];
    } else {
      for (int k = from; k > to; k--) g_sp[k] = g_sp[k - 1];
    }
    g_sp[to] = tmp;
    world_reindex();
    return true;
  }
  return false;
}

// ---- Scenarios ----

static void test_render_diff_and_bar_recovery(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  world_add_space(1, "p1", false);
  int g1 = world_add_space(1, "g1", true);
  int g2 = world_add_space(1, "g2", false);
  int m1 = world_add_space(2, "m1", true);
  world_add_space(2, "m2", false);
  names_set("g1", "dev");

  // Full render paints non-pinned spaces (2..5) with primary name mirrored onto D2.
  render(true);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.2 icon=1 dev "));
  assert(bar_flushed_contains("space.4 icon=1 dev "));
  assert(!bar_flushed_contains("space.1 "));

  // Unchanged state emits zero bar updates.
  bar_record_clear();
  render(false);
  assert(v_nbar_flushed == 0);

  // Unread CCM session on mirror space m1 propagates unread badge (blue + robot) to both space.2 (g1) and space.4 (m1).
  world_add_win(9001, g_sp[m1].sid);
  g_ccm[0] = (struct ccm_session){.wid = 9001, .unread = 1};
  g_nccm = 1;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.2 icon=1 dev \xf3\xb0\x9a\xa9"));
  assert(bar_flushed_contains("space.4 icon=1 dev \xf3\xb0\x9a\xa9"));
  assert(bar_flushed_contains("background.color=" COL_UNREAD));
  assert(!bar_flushed_contains("space.3")); // untouched general space omitted from diff

  // Multi-state space (waiting + unread + running + background) uses waiting color and stacks alert, robot, and cog glyphs (no running indicator).
  bar_record_clear();
  world_add_win(9002, g_sp[g2].sid);
  g_ccm[1] = (struct ccm_session){.wid = 9002, .waiting = 1};
  g_ccm[2] = (struct ccm_session){.wid = 9002, .unread = 1};
  g_ccm[3] = (struct ccm_session){.wid = 9002, .running = 1};
  g_ccm[4] = (struct ccm_session){.wid = 9002, .background = 1};
  g_nccm = 5;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.3 icon=2 \xf3\xb0\x80\xa8 \xf3\xb0\x9a\xa9 \xf3\xb0\x92\x93"));
  assert(!bar_flushed_contains("\xf3\xb0\x91\x90"));
  assert(bar_flushed_contains("icon.color=" COL_WAITING));

  // Running + unread on space 3 uses unread blue color + robot glyph (running is hidden while unread is present).
  bar_record_clear();
  g_ccm[1] = (struct ccm_session){.wid = 9002, .unread = 1};
  g_ccm[2] = (struct ccm_session){.wid = 9002, .running = 1};
  g_nccm = 3;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.3 icon=2 \xf3\xb0\x9a\xa9"));
  assert(bar_flushed_contains("icon.color=" COL_UNREAD));

  // Running + background on space 3 uses running green color with only the background cog glyph.
  bar_record_clear();
  g_ccm[1] = (struct ccm_session){.wid = 9002, .running = 1};
  g_ccm[2] = (struct ccm_session){.wid = 9002, .background = 1};
  g_nccm = 3;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.3 icon=2 \xf3\xb0\x92\x93"));
  assert(bar_flushed_contains("icon.color=" COL_RUNNING));

  // Background only on space 3 uses teal color and cog glyph.
  bar_record_clear();
  g_ccm[1] = (struct ccm_session){.wid = 9002, .background = 1};
  g_nccm = 2;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.3 icon=2 \xf3\xb0\x92\x93"));
  assert(bar_flushed_contains("icon.color=" COL_BACKGROUND));
  g_nccm = 1; // restore before bar failure test

  // Bar flush failure resets diff cache and schedules a 1000ms full repaint upon recovery.
  (void)g1;
  bar_record_clear();
  v_bar_fail = true;
  names_set("g2", "ops");
  render(false);
  assert(v_nbar_flushed == 0);
  for (int i = 0; i < 5; i++) { // sweeps while the bar stays down share the one pending retry
    render(false);
    assert(v_ntimers == 1);
    clock_advance(5000);
  }
  v_bar_fail = false;
  clock_advance(1000);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.3 icon=2 ops "));
  assert(bar_flushed_contains("space.2 icon=1 dev "));
  printf("ok    replay: render diff, mirror CCM propagation, and bar recovery\n");
}

static void test_mirror_switch(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(1, "g2", false);
  world_add_space(2, "m1", true);
  world_add_space(2, "m2", false);
  world_reindex();

  // Baseline sync records initial visibility.
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;
  sync_now();
  assert(v_nsa_switches == 0);

  // User focuses g2 on D1 -> D2 switches instantly to m2 via SA, then SkyLight settles.
  world_set_visible(1, "g2");
  v_active_sid = g_sp[sp_by_uuid("g2")].sid;
  sync_now();
  assert(v_nsa_switches == 1);
  assert(v_sa_switches[0] == g_sp[sp_by_uuid("m2")].sid);
  sync_now(); // SkyLight notification after SA switch updates g_prev_vis to {g2, m2}
  assert(v_nsa_switches == 1);

  // User focuses m1 on D2 -> D1 switches instantly to g1 via SA, then SkyLight settles.
  world_set_visible(2, "m1");
  v_active_sid = g_sp[sp_by_uuid("m1")].sid;
  sync_now();
  assert(v_nsa_switches == 2);
  assert(v_sa_switches[1] == g_sp[sp_by_uuid("g1")].sid);
  sync_now();
  assert(v_nsa_switches == 2);

  // User focuses pinned p1 on D1 -> unpaired, so D2 is left alone.
  world_set_visible(1, "p1");
  v_active_sid = g_sp[sp_by_uuid("p1")].sid;
  sync_now();
  assert(v_nsa_switches == 2);
  printf("ok    replay: bidirectional mirror switch and pinned-space exclusion\n");
}

static void test_display_connect_yabai_lag_and_pull(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 1;
  mirror_init_displays(1);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(1, "g2", false);
  names_set("stray-user", "notes");

  // External monitor plugs in: macOS starts D2 with one blank mirror + one named user space,
  // while yabai lags for 2 polls reporting only 1 display.
  g_ndisplays = 2;
  world_add_space(2, "m1", true);
  world_add_space(2, "stray-user", false);
  v_yabai_lag_ticks = 2;

  on_display_reconfig(2, 0, NULL);
  clock_advance(1400); // still inside 1500ms debounce
  assert(sp_by_uuid("stray-user") >= 0 && g_sp[sp_by_uuid("stray-user")].display == 2);

  // Advance past debounce + yabai lag retries + user-space pull + mirror creation.
  clock_advance(6000);
  int stray = sp_by_uuid("stray-user");
  assert(stray >= 0 && g_sp[stray].display == 1); // pulled home to D1

  int d1g = 0, d2 = 0;
  for (int i = 0; i < g_nsp; i++) {
    if (g_sp[i].display == 1 && g_sp[i].mc > PINNED) d1g++;
    if (g_sp[i].display == 2) d2++;
  }
  assert(d1g == 3 && d2 == 3); // g1, g2, stray-user each paired on D2
  assert(bar_flushed_contains("--trigger space_change"));

  // Verify pairs file persisted all 3 pairs.
  FILE* f = fopen(g_pairs_path, "r");
  assert(f != NULL);
  int pairs = 0;
  char a[40], b[40];
  while (fscanf(f, "%39s %39s", a, b) == 2) pairs++;
  fclose(f);
  assert(pairs == 3);
  printf("ok    replay: display connect handles yabai lag, user-space pull, and pair creation\n");
}

static void test_display_flap_debounce_and_reconcile(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(1, "g2", false);
  int m1 = world_add_space(2, "m1", true);
  world_add_space(2, "m2", false);
  world_add_win(7001, g_sp[m1].sid);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;
  sync_now(); // snapshots mirror window 7001 -> (m1, g1)

  // Cable flap: 2 -> 1 at t=0, macOS strands window 7001 onto g1, then 1 -> 2 at t=800ms.
  g_ndisplays = 1;
  g_win[0].sid = g_sp[sp_by_uuid("g1")].sid;
  on_display_reconfig(2, 0, NULL);
  clock_advance(800);
  assert(v_destroys == 0); // debounced: no premature disconnect

  g_ndisplays = 2;
  on_display_reconfig(2, 0, NULL);
  clock_advance(1400); // still within 1500ms of second event
  assert(v_destroys == 0);

  clock_advance(1000); // debounce fires with 2 displays -> reconciles stranded window back to m1
  assert(v_destroys == 0);
  assert(g_win[0].sid == g_sp[sp_by_uuid("m1")].sid);
  printf("ok    replay: rapid cable flap debounced and stranded window reconciled\n");
}

static void test_display_disconnect_and_deferred_retry(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "dp1", false);
  world_add_space(1, "dg1", true);
  world_add_space(1, "dg2", false);
  world_add_space(2, "dm1", true);
  world_add_space(2, "dm2", false);
  world_add_win(8001, g_sp[sp_by_uuid("dm2")].sid);
  v_active_sid = g_sp[sp_by_uuid("dg1")].sid;
  sync_now(); // persists pairs file (dm1->dg1, dm2->dg2)

  // Monitor disconnects: macOS folds dm1 & dm2 onto D1. Window 8001 refuses to move on the first
  // disconnect pass, so dm1 is destroyed now and dm2 is deferred for 2500ms.
  g_ndisplays = 1;
  g_sp[sp_by_uuid("dm1")].display = 1;
  g_sp[sp_by_uuid("dm2")].display = 1;
  v_block_window_moves = true;
  on_display_reconfig(2, 0, NULL);
  clock_advance(1600);
  assert(sp_by_uuid("dm1") < 0);  // empty mirror destroyed immediately
  assert(sp_by_uuid("dm2") >= 0); // occupied mirror deferred

  // Unblock window moves before the 2500ms repass fires.
  v_block_window_moves = false;
  clock_advance(2600);
  assert(sp_by_uuid("dm2") < 0); // deferred mirror now emptied and destroyed
  assert(g_win[0].sid == g_sp[sp_by_uuid("dg2")].sid); // window rescued to primary dg2

  // Pairs file should now be empty.
  FILE* f = fopen(g_pairs_path, "r");
  assert(f != NULL);
  char a[40], b[40];
  assert(fscanf(f, "%39s %39s", a, b) != 2);
  fclose(f);
  printf("ok    replay: display disconnect rescues windows, defers stubborn mirror, and cleans up\n");
}

static void test_unplug_during_connect(const char* pairs_file) {
  world_reset(pairs_file);
  world_add_space(1, "up1", false);
  world_add_space(1, "ug1", true);
  world_add_space(1, "ug2", false);
  world_add_space(1, "ug3", false);
  world_add_space(1, "ug4", false);
  v_active_sid = g_sp[sp_by_uuid("ug1")].sid;

  g_ndisplays = 2;
  world_add_space(2, "um1", true);
  on_display_reconfig(2, 0, NULL);
  clock_advance(2000);
  int made = 0;
  for (int i = 0; i < g_nsp; i++)
    if (strncmp(g_sp[i].uuid, "created-", 8) == 0) {
      world_add_win(8100 + (uint32_t)made, g_sp[i].sid);
      made++;
    }
  assert(made > 0 && made < 3); // the connect is part way

  world_add_win(8150, g_sp[sp_by_uuid("um1")].sid);

  g_ndisplays = 1;
  for (int i = 0; i < g_nsp; i++) g_sp[i].display = 1;
  on_display_reconfig(2, 0, NULL);
  clock_advance(120000);
  assert(g_nsp == 5);
  for (int i = 0; i < g_nsp; i++) assert(strncmp(g_sp[i].uuid, "created-", 8) != 0);
  // Each window is folded onto the space its mirror was made for.
  assert(g_win[0].sid == g_sp[sp_by_uuid("ug2")].sid);
  assert(g_win[g_nwin - 1].wid == 8150 && g_win[g_nwin - 1].sid == g_sp[sp_by_uuid("ug1")].sid);
  printf("ok    replay: unplug during a connect removes the mirrors made so far\n");
}

static void test_orphan_mirror_sweep(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(2, "m1", true);
  world_add_space(2, "unknown", false);
  world_add_space(2, "orphan", false);
  FILE* f = fopen(g_pairs_path, "w");
  assert(f && fputs("m1 g1\norphan gone\n", f) >= 0 && fclose(f) == 0);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;

  sync_now();
  clock_advance(1000);
  assert(sp_by_uuid("orphan") >= 0); // the list may only be incomplete for now
  clock_advance(2000);
  assert(sp_by_uuid("orphan") < 0);
  sync_now();
  clock_advance(5000);
  assert(sp_by_uuid("unknown") >= 0); // empty and surplus, but not on record as a mirror
  printf("ok    replay: orphan sweep destroys a recorded mirror without its workspace and nothing else\n");
}

// Puts a fullscreen space right after prev, on prev's display, and shows it.
static void world_enter_fullscreen(const char* prev, const char* uuid) {
  int display = g_sp[sp_by_uuid(prev)].display;
  world_add_space(display, uuid, false);
  int i = sp_by_uuid(uuid), p = sp_by_uuid(prev);
  struct sp t = g_sp[i];
  t.fullscreen = true;
  for (int k = i; k > p + 1; k--) g_sp[k] = g_sp[k - 1];
  g_sp[p + 1] = t;
  world_reindex();
  world_set_visible(display, uuid);
  v_active_sid = g_sp[sp_by_uuid(uuid)].sid;
}

static void assert_pairs_file(const char* want) {
  char got[512] = "";
  FILE* f = fopen(g_pairs_path, "r");
  assert(f != NULL);
  got[fread(got, 1, sizeof(got) - 1, f)] = '\0';
  fclose(f);
  assert(strcmp(got, want) == 0);
}

static void test_fullscreen_keeps_pairs(const char* pairs_file) {
  const char* pairs = "fm1 fg1\nfm2 fg2\nfm3 fg3\n";
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "fp", false);
  world_add_space(1, "fg1", true);
  world_add_space(1, "fg2", false);
  world_add_space(1, "fg3", false);
  world_add_space(2, "fm1", true);
  world_add_space(2, "fm2", false);
  world_add_space(2, "fm3", false);
  v_active_sid = g_sp[sp_by_uuid("fg1")].sid;
  sync_now();
  assert_pairs_file(pairs);

  // On display 2, the last mirror is empty but still a mirror; the bar keeps the numbers and marks the new item.
  bar_record_clear();
  world_enter_fullscreen("fm1", "full2");
  sync_now();
  sync_now();
  v_active_sid = g_sp[sp_by_uuid("fg1")].sid; // focus on the other display
  full_resync("wake");
  assert(v_destroys == 0 && v_nsa_switches == 0);
  assert_pairs_file(pairs);
  assert(bar_flushed_contains("space.6 icon=\xf3\xb0\x8a\x93 "));
  assert(bar_flushed_contains("space.7 icon=2 "));
  char err[64] = "";
  destroy_space(sp_by_uuid("full2"), err, sizeof(err));
  v_destroys = 0;

  // On display 1, an unplug during fullscreen still folds each mirror onto its own space.
  world_add_win(8201, g_sp[sp_by_uuid("fm2")].sid);
  world_add_win(8202, g_sp[sp_by_uuid("fm3")].sid);
  world_set_visible(2, "fm1");
  world_enter_fullscreen("fg1", "full1");
  sync_now();
  assert_pairs_file(pairs);
  g_ndisplays = 1;
  for (int i = 0; i < g_nsp; i++) g_sp[i].display = 1;
  on_display_reconfig(2, 0, NULL);
  clock_advance(6000);
  assert(g_win[0].sid == g_sp[sp_by_uuid("fg2")].sid);
  assert(g_win[1].sid == g_sp[sp_by_uuid("fg3")].sid);

  // Plugging back in makes one mirror per workspace, none for the fullscreen space.
  g_ndisplays = 2;
  world_add_space(2, "fresh", true);
  on_display_reconfig(2, 0, NULL);
  clock_advance(10000);
  int d2 = 0;
  for (int i = 0; i < g_nsp; i++) if (g_sp[i].display == 2) d2++;
  assert(d2 == 3 && g_sp[sp_by_uuid("full1")].pair == -1);
  printf("ok    replay: fullscreen spaces stay out of pairing, sweep, unplug and connect\n");
}

// Runs before every other test, while render.c still holds the state a new process starts with.
static void test_startup_restores_theater_widgets(const char* pairs_file) {
  world_reset(pairs_file);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;

  v_bar_fail = true; // the bar may come up after spacesd
  full_resync("startup");
  v_bar_fail = false;
  clock_advance(1000);
  assert(bar_flushed_contains("--set battery display=all drawing=on"));
  assert(bar_flushed_contains("--set status_bracket display=all drawing=on"));
  assert(bar_flushed_contains("--set media.anchor display=all updates=on"));

  bar_record_clear();
  full_resync("repaint");
  assert(!bar_flushed_contains("status_bracket"));
  printf("ok    replay: startup shows widgets a previous spacesd hid, once\n");
}

static void test_theater_bar_single_and_dual_display(const char* pairs_file) {
  // Single display: theater hides non-essential widgets, restores on space switch, recovers on bar fail.
  world_reset(pairs_file);
  g_ndisplays = 1;
  mirror_init_displays(1);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(1, "g2", false);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;
  render(true);
  assert(!bar_flushed_contains("status_bracket")); // a full repaint leaves widgets that already show alone

  bar_record_clear();
  assert(theater_add(g_theater, &g_ntheater, MAX_SPACES, "g1") != NULL);
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("--set battery drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set status_bracket drawing=off"));
  assert(bar_flushed_contains("--set cpu_bracket drawing=off"));
  assert(bar_flushed_contains("--set theme drawing=off"));
  assert(bar_flushed_contains("--set okiro drawing=off"));
  assert(bar_flushed_contains("--set okiro_bracket drawing=off"));
  assert(bar_flushed_contains("--set todo.personal drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set todo.work drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set media.anchor display=0 updates=off popup.drawing=off"));
  assert(!bar_flushed_contains("--set clock "));
  assert(!bar_flushed_contains("apps_bracket"));
  assert(!bar_flushed_contains("spacer.2"));

  // Switch to g2 -> full bar immediately restored; g1 stays in theater table.
  bar_record_clear();
  world_set_visible(1, "g2");
  v_active_sid = g_sp[sp_by_uuid("g2")].sid;
  sync_now();
  assert(g_ntheater == 1);
  assert(bar_flushed_contains("--set status_bracket display=all drawing=on"));
  assert(bar_flushed_contains("--set media.anchor display=all updates=on"));
  assert(bar_flushed_contains("--set okiro display=all drawing=on"));
  assert(bar_flushed_contains("--set okiro_bracket display=all drawing=on"));

  // Switch back to g1 -> minimal bar returns.
  bar_record_clear();
  world_set_visible(1, "g1");
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;
  sync_now();
  assert(bar_flushed_contains("--set status_bracket drawing=off"));

  // Bar failure while exiting theater recovers on the 1000ms retry.
  bar_record_clear();
  v_bar_fail = true;
  assert(theater_remove(g_theater, &g_ntheater, "g1", NULL));
  render(false);
  assert(v_nbar_flushed == 0);
  v_bar_fail = false;
  clock_advance(1000);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("--set status_bracket display=all drawing=on"));

  // Dual display: theater on D1 only scopes widgets to display=2; destroying g1 prunes theater and restores all.
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(1, "g2", false);
  world_add_space(2, "m1", true);
  world_add_space(2, "m2", false);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;
  render(true);

  bar_record_clear();
  assert(theater_add(g_theater, &g_ntheater, MAX_SPACES, "g1") != NULL);
  render(false);
  assert(bar_flushed_contains("--set status_bracket display=2 drawing=on"));
  assert(bar_flushed_contains("--set okiro display=2 drawing=on"));
  assert(!bar_flushed_contains("--set okiro display=2 drawing=on popup.drawing"));
  assert(bar_flushed_contains("--set media.anchor display=2 updates=on popup.drawing=off"));

  bar_record_clear();
  char err[64] = "";
  destroy_space(sp_by_uuid("g1"), err, sizeof(err));
  world_set_visible(1, "g2");
  sync_now();
  assert(g_ntheater == 0);
  assert(bar_flushed_contains("--set status_bracket display=all drawing=on"));
  printf("ok    replay: theater bar visibility across space switch, recovery, dual display, and destroy\n");
}

// The bar rejects a --set of an item it does not have, so only the spacers sketchybarrc adds may be named.
static void test_theater_bar_notch_groups(const char* pairs_file) {
  for (int on = 0; on < 8; on++) {
    bool theme = on & 1, okiro = on & 2, todos = on & 4;
    world_reset(pairs_file);
    g_cfg.w_theme = theme;
    g_cfg.w_okiro = okiro;
    if (!todos) g_cfg.ntodos = 0;
    mirror_init_displays(1);
    world_add_space(1, "p1", false);
    world_add_space(1, "g1", true);
    v_active_sid = g_sp[sp_by_uuid("g1")].sid;
    render(true);
    bar_record_clear();
    assert(theater_add(g_theater, &g_ntheater, MAX_SPACES, "g1") != NULL);
    render(false);
    assert(bar_flushed_contains("--set spacer.notch_gap drawing=off") == (theme || okiro || todos));
    assert(bar_flushed_contains("--set theme_bracket drawing=off") == theme);
    assert(bar_flushed_contains("--set okiro drawing=off") == okiro);
    assert(!bar_flushed_contains("--set okiro drawing=off popup.drawing"));
    assert(bar_flushed_contains("--set okiro_bracket drawing=off") == okiro);
    assert(bar_flushed_contains("--set todo_bracket drawing=off") == todos);
    assert(bar_flushed_contains("--set spacer.theme_okiro drawing=off") == (theme && okiro));
    assert(bar_flushed_contains("--set spacer.okiro_todo drawing=off") == (okiro && todos));
    assert(bar_flushed_contains("--set spacer.theme_todo drawing=off") == (theme && !okiro && todos));
  }
  printf("ok    replay: theater hides exactly the enabled groups left of the notch and the spacers between them\n");
}

static void test_autofocus_close_and_guards(const char* pairs_file) {
  // 1. Active app closes its last window on active space (while keeping another window on space 3)
  //    -> focuses topmost remaining window on space 2 after settle, then chain-closes to third window.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  int g1 = world_add_space(1, "g1", true);
  int g2 = world_add_space(1, "g2", false);
  uint64_t sid1 = g_sp[g1].sid;
  uint64_t sid2 = g_sp[g2].sid;
  v_active_sid = sid1;

  // Z-order on sid1: pid 100 (wid 101), pid 200 (wid 201), pid 300 (wid 301).
  // pid 100 also has wid 102 on sid2.
  world_add_win_pid(101, sid1, 100);
  world_add_win_pid(201, sid1, 200);
  world_add_win_pid(301, sid1, 300);
  world_add_win_pid(102, sid2, 100);

  v_front_pid = 100;
  autofocus_app_activated(100);
  assert(v_watched_pid == 100);

  // Closing wid 101 leaves pid 100 with 0 windows on sid1 (wid 102 still on sid2).
  // Even if wid 101 is still fading out in WindowServer, passing its wid triggers in 50ms.
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(30);
  assert(v_nax_focus == 0); // still inside 50ms settle window
  clock_advance(30);
  assert(v_nax_focus == 1);
  assert(v_ax_focus_pids[0] == 200 && v_ax_focus_wids[0] == 201);
  world_remove_win(101);

  // Chain close: macOS activates pid 200, then pid 200 closes wid 201 -> focuses pid 300 (wid 301).
  autofocus_app_activated(200);
  world_remove_win(201);
  autofocus_window_event(200, 201, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 2);
  assert(v_ax_focus_pids[1] == 300 && v_ax_focus_wids[1] == 301);

  // Empty space guard: pid 300 closes last window on sid1 -> no remaining window, no-op.
  autofocus_app_activated(300);
  world_remove_win(301);
  autofocus_window_event(300, 301, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 2);

  // 2. Fallback animation lag recheck (when departing wid is unknown = 0): minimize notification
  //    arrives while window is still on-screen; once it orders out at 200ms, focus fires without
  //    stacking an extra settle delay.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  g1 = world_add_space(1, "g1", true);
  sid1 = g_sp[g1].sid;
  v_active_sid = sid1;
  world_add_win_pid(401, sid1, 400);
  world_add_win_pid(501, sid1, 500);
  v_front_pid = 400;
  autofocus_app_activated(400);
  autofocus_window_event(400, 0, "miniaturized"); // wid unknown, still on-screen at t=0
  clock_advance(190);
  world_remove_win(401); // animation completes and orders window out
  clock_advance(20);     // next 25ms tick (t=200ms) sees order-out and focuses immediately
  assert(v_nax_focus == 1 && v_ax_focus_wids[0] == 501);

  // A minimized window that comes back counts again: closing the app's other window keeps focus on the app.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  g1 = world_add_space(1, "g1", true);
  sid1 = g_sp[g1].sid;
  v_active_sid = sid1;
  world_add_win_pid(101, sid1, 100);
  world_add_win_pid(102, sid1, 100);
  world_add_win_pid(201, sid1, 200);
  v_front_pid = 100;
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "miniaturized");
  clock_advance(2000);
  world_add_win_pid(101, sid1, 100);
  autofocus_window_event(100, 101, "deminiaturized");
  world_remove_win(102);
  autofocus_window_event(100, 102, "destroyed");
  clock_advance(300);
  assert(v_nax_focus == 0);

  // 3. Multi-window same app: closing 1 of 2 windows on sid1 must NOT steal focus.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  g1 = world_add_space(1, "g1", true);
  sid1 = g_sp[g1].sid;
  v_active_sid = sid1;
  world_add_win_pid(101, sid1, 100);
  world_add_win_pid(102, sid1, 100);
  world_add_win_pid(201, sid1, 200);
  v_front_pid = 100;
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(300);
  assert(v_nax_focus == 0);

  // 4. Guards: quitting app, space switch mid-settle, display reconfig, shadow mode, windowless activation,
  //    unfocusable top candidate fallthrough.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  g1 = world_add_space(1, "g1", true);
  g2 = world_add_space(1, "g2", false);
  sid1 = g_sp[g1].sid;
  sid2 = g_sp[g2].sid;
  v_active_sid = sid1;
  world_add_win_pid(101, sid1, 100);
  world_add_win_pid(201, sid1, 200);
  world_add_win_pid(301, sid1, 300);
  v_front_pid = 100;
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(25);
  autofocus_app_terminated(100); // Cmd+Q terminates during settle
  clock_advance(60);
  assert(v_nax_focus == 0);

  // Space switch mid-settle cancels auto-focus.
  world_add_win_pid(101, sid1, 100);
  v_front_pid = 100;
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(25);
  world_set_visible(1, "g2");
  v_active_sid = sid2;
  sync_now();
  clock_advance(60);
  assert(v_nax_focus == 0);

  // Display reconfiguration suppresses auto-focus.
  world_set_visible(1, "g1");
  v_active_sid = sid1;
  world_add_win_pid(101, sid1, 100);
  sync_now();
  on_display_reconfig(1, 0, NULL);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 0);
  clock_advance(1600); // settle reconfig debounce

  // Shadow mode suppresses auto-focus.
  g_shadow = true;
  world_add_win_pid(101, sid1, 100);
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 0);
  g_shadow = false;

  // Unfocusable top candidate (wid 201) falls through to wid 301.
  v_reject_wid = 201;
  world_add_win_pid(101, sid1, 100);
  autofocus_app_activated(100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 1 && v_ax_focus_wids[0] == 301 && v_ax_focus_pids[0] == 300);

  // Freshly launched app whose AX server is not ready yet retries with backoff and tracks windows.
  world_reset(pairs_file);
  g_ndisplays = 1;
  world_add_space(1, "p1", false);
  g1 = world_add_space(1, "g1", true);
  sid1 = g_sp[g1].sid;
  v_active_sid = sid1;
  world_add_win_pid(201, sid1, 200);
  v_front_pid = 100;
  v_ax_watch_lag = 2; // first 2 watch attempts return kAXErrorCannotComplete
  autofocus_app_activated(100);
  assert(v_watched_pid == 0);
  clock_advance(200);
  world_add_win_pid(101, sid1, 100); // window maps while AX retries
  clock_advance(400);
  assert(v_watched_pid == 100);
  world_remove_win(101);
  autofocus_window_event(100, 101, "destroyed");
  clock_advance(60);
  assert(v_nax_focus == 1 && v_ax_focus_wids[0] == 201 && v_ax_focus_pids[0] == 200);

  // A window entering native fullscreen is on no space, and its new one is listed without a window. An app that closes
  // its window while a fullscreen space elsewhere has one still hands over the focus.
  for (int closes = 0; closes < 2; closes++) {
    world_reset(pairs_file);
    g_ndisplays = 1;
    world_add_space(1, "p1", false);
    g1 = world_add_space(1, "g1", true);
    sid1 = g_sp[g1].sid;
    v_active_sid = sid1;
    world_add_win_pid(101, sid1, 100);
    world_add_win_pid(201, sid1, 200);
    v_front_pid = 100;
    autofocus_app_activated(100);
    g2 = world_add_space(1, "full", false);
    g_sp[g2].fullscreen = true;
    if (closes) world_add_win_pid(102, g_sp[g2].sid, 100);
    world_remove_win(101);
    // AppKit animates with a window of its own, which it closes.
    autofocus_window_event(100, closes ? 101 : 999, "destroyed");
    clock_advance(300);
    assert(v_nax_focus == closes);
  }

  printf("ok    replay: autofocus on close/minimize, chain close, and all guards\n");
}

static void write_file(const char* path, const char* text) {
  FILE* f = fopen(path, "w");
  assert(f != NULL);
  assert(fputs(text, f) >= 0);
  assert(fclose(f) == 0);
}

static void set_status_file(const char* config, const char* path) {
  char js[256];
  if (path) snprintf(js, sizeof(js), "{\"session_status_file\": \"%s\"}", path);
  else snprintf(js, sizeof(js), "{\"session_status_file\": null}");
  write_file(config, js);
  config_reload();
  g_cfg.npapps = 0;
  full_resync("repaint");
}

static void test_repaint_follows_session_status_path(const char* pairs_file) {
  world_reset(pairs_file);
  world_add_space(1, "p1", false);
  int g1 = world_add_space(1, "g1", true);
  world_add_win(9001, g_sp[g1].sid);

  char dir[] = "/tmp/spacesd_replay_reload_XXXXXX";
  assert(mkdtemp(dir) != NULL);
  char config[64], old_path[64], new_path[64];
  snprintf(config, sizeof(config), "%s/config.json", dir);
  snprintf(old_path, sizeof(old_path), "%s/old.json", dir);
  snprintf(new_path, sizeof(new_path), "%s/new.json", dir);
  write_file(old_path, "{\"sessions\":{\"a\":{\"state\":\"waiting\",\"window\":9001}}}");
  write_file(new_path, "{\"sessions\":{\"a\":{\"state\":\"unread\",\"window\":9001}}}");
  setenv("KUUKAN_CONFIG", config, 1);
  setenv("HOME", dir, 1);

  set_status_file(config, old_path);
  assert(g_nccm == 1 && g_ccm[0].waiting == 1);
  set_status_file(config, NULL);
  assert(g_nccm == 0);
  set_status_file(config, new_path);
  assert(g_nccm == 1 && g_ccm[0].unread == 1);

  // The watcher follows too: a later write to the new file reaches the bar, one to the old file does not.
  bar_record_clear();
  write_file(old_path, "{\"sessions\":{}}");
  ccm_poll();
  assert(g_nccm == 1 && v_nbar_flushed == 0);
  write_file(new_path, "{\"sessions\":{\"a\":{\"state\":\"idle\",\"window\":9001}}}");
  ccm_poll();
  assert(g_nccm == 0 && bar_flushed_contains("space.2 icon=1 "));

  ccm_unwatch();
  unsetenv("KUUKAN_CONFIG");
  unlink(config);
  unlink(old_path);
  unlink(new_path);
  rmdir(dir);
  printf("ok    replay: repaint moves the session-status watch to the configured path\n");
}

int main(void) {
  char tmpl[] = "/tmp/spacesd_replay_pairs_XXXXXX";
  int fd = mkstemp(tmpl);
  assert(fd >= 0);
  close(fd);

  test_startup_restores_theater_widgets(tmpl);
  test_render_diff_and_bar_recovery(tmpl);
  test_mirror_switch(tmpl);
  test_display_connect_yabai_lag_and_pull(tmpl);
  test_display_flap_debounce_and_reconcile(tmpl);
  test_display_disconnect_and_deferred_retry(tmpl);
  test_unplug_during_connect(tmpl);
  test_orphan_mirror_sweep(tmpl);
  test_fullscreen_keeps_pairs(tmpl);
  test_theater_bar_single_and_dual_display(tmpl);
  test_theater_bar_notch_groups(tmpl);
  test_autofocus_close_and_guards(tmpl);
  test_repaint_follows_session_status_path(tmpl);

  clock_clear();
  unlink(tmpl);
  printf("all replay tests passed\n");
  return 0;
}
