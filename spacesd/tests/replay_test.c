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

#include "../src/bar.h"
#include "../src/ccm.h"
#include "../src/colors.h"
#include "../src/config.h"
#include "../src/mirror.h"
#include "../src/model.h"
#include "../src/papp.h"
#include "../src/render.h"
#include "../src/skylight.h"
#include "../src/state.h"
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

static void world_add_win(uint32_t wid, uint64_t sid) {
  assert(g_nwin < MAX_WINDOWS);
  g_win[g_nwin].wid = wid;
  g_win[g_nwin].sid = sid;
  g_nwin++;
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
  render_reset();
  mirror_init_displays(1);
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
int active_primary(void) { return visible_on_display(1); }

bool rebuild_spaces(void) { world_reindex(); return true; }
void rebuild_windows(void) {}
void wait_rebuild(void) { world_reindex(); }
int find_new_space(char snapshot[][40], int snap_n) {
  return find_new_space_in(g_sp, g_nsp, snapshot, snap_n);
}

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
void names_set(const char* uuid, const char* name) {
  assert(g_nnames < MAX_NAMES);
  snprintf(g_names[g_nnames].uuid, sizeof(g_names[g_nnames].uuid), "%s", uuid);
  snprintf(g_names[g_nnames].name, sizeof(g_names[g_nnames].name), "%s", name);
  g_nnames++;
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
bool sls_ax_trusted(void) { return true; }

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
  world_add_space(1, "g2", false);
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

  // Unread CCM session on mirror space m1 propagates unread badge to both space.2 (g1) and space.4 (m1).
  world_add_win(9001, g_sp[m1].sid);
  g_ccm[0] = (struct ccm_session){.wid = 9001, .unread = 1, .running = 0};
  g_nccm = 1;
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("space.2 icon=1 dev \xf3\xb0\x9a\xa9"));
  assert(bar_flushed_contains("space.4 icon=1 dev \xf3\xb0\x9a\xa9"));
  assert(!bar_flushed_contains("space.3")); // untouched general space omitted from diff

  // Bar flush failure resets diff cache and schedules a 1000ms full repaint upon recovery.
  (void)g1;
  bar_record_clear();
  v_bar_fail = true;
  names_set("g2", "ops");
  render(false);
  assert(v_nbar_flushed == 0);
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

static void test_orphan_mirror_sweep(const char* pairs_file) {
  world_reset(pairs_file);
  g_ndisplays = 2;
  mirror_init_displays(2);
  world_add_space(1, "p1", false);
  world_add_space(1, "g1", true);
  world_add_space(2, "m1", true);
  world_add_space(2, "orphan-busy", false);
  world_add_space(2, "orphan-empty", false);
  world_add_win(6001, g_sp[sp_by_uuid("orphan-busy")].sid);
  v_active_sid = g_sp[sp_by_uuid("g1")].sid;

  sync_now();
  assert(sp_by_uuid("orphan-empty") < 0);  // empty unpaired D2 space swept
  assert(sp_by_uuid("orphan-busy") >= 0);  // occupied unpaired D2 space preserved
  printf("ok    replay: orphan D2 sweep destroys empty orphan and keeps occupied space\n");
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
  assert(!bar_flushed_contains("status_bracket")); // normal startup does not spam widget updates

  bar_record_clear();
  assert(theater_add(g_theater, &g_ntheater, MAX_SPACES, "g1") != NULL);
  render(false);
  assert(v_nbar_flushed == 1);
  assert(bar_flushed_contains("--set battery drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set status_bracket drawing=off"));
  assert(bar_flushed_contains("--set cpu_bracket drawing=off"));
  assert(bar_flushed_contains("--set theme drawing=off"));
  assert(bar_flushed_contains("--set todo.personal drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set todo.work drawing=off popup.drawing=off"));
  assert(bar_flushed_contains("--set media.anchor updates=off drawing=off popup.drawing=off"));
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

int main(void) {
  char tmpl[] = "/tmp/spacesd_replay_pairs_XXXXXX";
  int fd = mkstemp(tmpl);
  assert(fd >= 0);
  close(fd);

  test_render_diff_and_bar_recovery(tmpl);
  test_mirror_switch(tmpl);
  test_display_connect_yabai_lag_and_pull(tmpl);
  test_display_flap_debounce_and_reconcile(tmpl);
  test_display_disconnect_and_deferred_retry(tmpl);
  test_orphan_mirror_sweep(tmpl);
  test_theater_bar_single_and_dual_display(tmpl);

  clock_clear();
  unlink(tmpl);
  printf("all replay tests passed\n");
  return 0;
}
