#include "state.h"
#include "file.h"
#include "skylight.h"
#include "workspace.h"
#include "yabai_ipc.h"
#include "papp.h"
#include <ColorSync/ColorSync.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct kuukan_config g_cfg;
char g_names_path[512];
char g_old_names_path[512];
char g_sock_path[512];
char g_ccm_path[512];
char g_pairs_path[512];
bool g_shadow = false;

struct sp g_sp[MAX_SPACES];
int g_nsp = 0;
int g_ndisplays = 0;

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

struct pin_entry g_pinned[MAX_PINNED];
int g_npinned = 0;
static uint64_t g_pin_timer_gen = 0;

uint64_t g_gen = 0;
uint64_t g_app_gen = 0;

void logln(const char* fmt, ...) {
  char ts[32];
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  strftime(ts, sizeof(ts), "%H:%M:%S", &tm);
  fprintf(stderr, "[%s] ", ts);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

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
  for (int w = 0; w < g_nwin; w++)
    if (g_win[w].sid == sid && !g_win[w].sticky) n++;
  return n;
}

int visible_on_display(int display) {
  for (int i = 0; i < g_nsp; i++)
    if (g_sp[i].display == display && g_sp[i].visible) return i;
  return -1;
}


// Same UUID->CGDirectDisplayID resolution as yabai display_manager.c.
static uint32_t display_id_from_ident(CFStringRef ident) {
  if (!ident) return CGMainDisplayID();
  if (CFStringCompare(ident, CFSTR("Main"), 0) == kCFCompareEqualTo)
    return CGMainDisplayID();
  CFUUIDRef uuid = CFUUIDCreateFromString(NULL, ident);
  if (!uuid) return CGMainDisplayID();
  CGDirectDisplayID did = CGDisplayGetDisplayIDFromUUID(uuid);
  CFRelease(uuid);
  return did ? (uint32_t)did : CGMainDisplayID();
}

// SLSCopyManagedDisplaySpaces returns per-display dicts in arrangement order.
bool rebuild_spaces(void) {
  CFArrayRef displays = SLSCopyManagedDisplaySpaces(g_cid);
  if (!displays) return false;
  int nsp = 0;
  int ndisp = (int)CFArrayGetCount(displays);
  int mc = 0;
  for (int d = 0; d < ndisp; d++) {
    CFDictionaryRef disp = CFArrayGetValueAtIndex(displays, d);
    CFStringRef ident = CFDictionaryGetValue(disp, CFSTR("Display Identifier"));
    uint32_t did = display_id_from_ident(ident);
    uint64_t cur = ident ? SLSManagedDisplayGetCurrentSpace(g_cid, ident) : 0;
    CFArrayRef spaces = CFDictionaryGetValue(disp, CFSTR("Spaces"));
    if (!spaces) continue;
    int n = (int)CFArrayGetCount(spaces);
    for (int s = 0; s < n && nsp < MAX_SPACES; s++) {
      CFDictionaryRef sd = CFArrayGetValueAtIndex(spaces, s);
      CFNumberRef sid_ref = CFDictionaryGetValue(sd, CFSTR("id64"));
      if (!sid_ref) continue;
      uint64_t sid = 0;
      CFNumberGetValue(sid_ref, kCFNumberSInt64Type, &sid);
      struct sp* e = &g_sp[nsp++];
      memset(e, 0, sizeof(*e));
      e->sid = sid;
      e->display = d + 1;
      e->display_id = did;
      e->mc = ++mc;
      e->visible = (sid == cur);
      // From the list itself: SLSSpaceGetType can answer after the space is gone, and then calls it a normal one.
      int type = 0;
      CFNumberRef type_ref = CFDictionaryGetValue(sd, CFSTR("type"));
      if (type_ref) CFNumberGetValue(type_ref, kCFNumberIntType, &type);
      e->fullscreen = type == 4; // yabai space.c:95
      e->unsure = !type_ref || !CFDictionaryGetValue(sd, CFSTR("uuid"));
      e->pair = -1;
      CFStringRef uuid_ref = CFDictionaryGetValue(sd, CFSTR("uuid"));
      if (uuid_ref) {
        CFStringGetCString(uuid_ref, e->uuid, sizeof(e->uuid),
                           kCFStringEncodingUTF8);
      } else {
        snprintf(e->uuid, sizeof(e->uuid), "sid-%llu",
                 (unsigned long long)sid);
      }
    }
  }
  CFRelease(displays);
  g_nsp = nsp;
  g_ndisplays = ndisp;
  pair_spaces(g_sp, g_nsp, g_ndisplays);
  return true;
}

bool settled_spaces(void) {
  static struct sp before[MAX_SPACES];
  int nbefore = -1, dbefore = 0;
  for (int t = 0; t < 20; t++) {
    if (t) usleep(SETTLE_US);
    if (!rebuild_spaces() || !spaces_sound(g_sp, g_nsp)) { nbefore = -1; continue; }
    if (g_ndisplays == dbefore && spaces_same(before, nbefore, g_sp, g_nsp)) return true;
    memcpy(before, g_sp, sizeof(before));
    nbefore = g_nsp;
    dbefore = g_ndisplays;
  }
  return false;
}

int settled_primary(void) {
  for (int t = 0; t < 4; t++) {
    uint64_t active = SLSGetActiveSpace(g_cid);
    if (!settled_spaces()) return -1;
    int i = sp_by_sid(active);
    if (i < 0 || SLSGetActiveSpace(g_cid) != active) continue;
    return g_sp[i].display != 1 && g_sp[i].pair >= 0 ? g_sp[i].pair : i;
  }
  return -1;
}

// Appends the space's windows to out, matching sketchybar app_windows.c:177-222. A space without windows answers with an
// empty array; NULL is a failed query or a space that is gone.
static bool list_windows(uint64_t sid, struct win* out, int* n) {
  CFNumberRef num = CFNumberCreate(NULL, kCFNumberSInt64Type, &sid);
  CFArrayRef space_list = CFArrayCreate(NULL, (const void**)&num, 1,
                                        &kCFTypeArrayCallBacks);
  CFRelease(num);
  uint64_t set_tags = 1, clear_tags = 0;
  CFArrayRef window_list = SLSCopyWindowsWithOptionsAndTags(
      g_cid, 0, space_list, 0x2, &set_tags, &clear_tags);
  CFRelease(space_list);
  if (!window_list) return false;
  if (CFArrayGetCount(window_list) == 0) { CFRelease(window_list); return true; }
  CFTypeRef query = SLSWindowQueryWindows(g_cid, window_list, 0x0);
  CFRelease(window_list);
  if (!query) return false;
  CFTypeRef it = SLSWindowQueryResultCopyWindows(query);
  CFRelease(query);
  if (!it) return false;
  pid_t self_pid = getpid();
  while (*n < MAX_WINDOWS && SLSWindowIteratorAdvance(it)) {
    if (!sls_iterator_window_suitable(it)) continue;
    uint32_t wid = SLSWindowIteratorGetWindowID(it);
    int wcid = 0;
    pid_t pid = 0;
    SLSGetWindowOwner(g_cid, wid, &wcid);
    SLSConnectionGetPID(wcid, &pid);
    if (pid == self_pid) continue;
    struct win* w = &out[(*n)++];
    w->wid = wid;
    w->sid = sid;
    w->pid = pid;
    w->sticky = (SLSWindowIteratorGetTags(it) & SLS_WINDOW_TAG_STICKY) != 0;
    w->app[0] = '\0';
    char* name = workspace_copy_app_name(pid);
    if (name) {
      snprintf(w->app, sizeof(w->app), "%s", name);
      free(name);
    }
  }
  CFRelease(it);
  return true;
}

bool rebuild_windows(void) {
  static struct win next[MAX_WINDOWS];
  int n = 0;
  for (int i = 0; i < g_nsp && n < MAX_WINDOWS; i++)
    if (!list_windows(g_sp[i].sid, next, &n)) return false;
  memcpy(g_win, next, sizeof(next[0]) * (size_t)n);
  g_nwin = n;
  return true;
}

bool settled_windows(void) {
  for (int t = 0; t < 20; t++) {
    if (t) usleep(SETTLE_US);
    if (rebuild_windows()) return true;
  }
  return false;
}

void wait_rebuild(void) { usleep(120000); rebuild_spaces(); }

// One list can miss a space that is still there, so a space counts as gone only when several in a row lack it.
int find_space(uint64_t sid) {
  for (int t = 0; t < 4; t++) {
    int i = sp_by_sid(sid);
    if (i >= 0) return i;
    usleep(SETTLE_US);
    rebuild_spaces();
  }
  return sp_by_sid(sid);
}

void snapshot_spaces(struct sid_set* seen) {
  seen->n = 0;
  rebuild_spaces();
  sid_set_add(seen, g_sp, g_nsp);
  usleep(SETTLE_US);
  rebuild_spaces();
  sid_set_add(seen, g_sp, g_nsp);
}

// Requires two consecutive sound, identical lists agreeing on the single new space, leaving g_sp settled.
int wait_new_space(const struct sid_set* seen) {
  static struct sp before[MAX_SPACES];
  int nbefore = -1, dbefore = 0;
  uint64_t last = 0;
  for (int t = 0; t < 130; t++) {
    if (t) usleep(SETTLE_US);
    if (!rebuild_spaces() || !spaces_sound(g_sp, g_nsp)) { nbefore = -1; last = 0; continue; }
    int nu = find_new_space_in(g_sp, g_nsp, seen);
    if (nu >= 0 && g_sp[nu].sid == last
        && g_ndisplays == dbefore && spaces_same(before, nbefore, g_sp, g_nsp))
      return nu;
    memcpy(before, g_sp, sizeof(before));
    nbefore = g_nsp;
    dbefore = g_ndisplays;
    last = nu >= 0 ? g_sp[nu].sid : 0;
  }
  return -1;
}

int spare_space(uint64_t sid, char* why, size_t whysz) {
  for (int t = 0; t < 2; t++) {
    if (t) usleep(SETTLE_US);
    rebuild_spaces();
    bool listed = settled_windows();
    int i = sp_by_sid(sid);
    const char* no = i < 0 ? "not listed"
                   : !spaces_sound(g_sp, g_nsp) ? "the space list is unclear"
                   : g_sp[i].fullscreen ? "fullscreen"
                   : g_sp[i].mc <= PINNED ? "pinned"
                   : name_for_uuid(g_sp[i].uuid) ? "it has a name"
                   : !listed ? "the window list is unclear"
                   : win_on_sid(sid) > 0 ? "it holds windows" : NULL;
    if (no) { snprintf(why, whysz, "kept: %s", no); return -1; }
  }
  return sp_by_sid(sid);
}

// Shows `to` instead of the space if it is on screen; true once two lists in a row have it off screen.
static bool leave_space(uint64_t sid, uint64_t to) {
  bool asked = false;
  // Up to 2.4 s for the SA socket to be back after a yabai reload, then 0.4 s for the switch.
  for (int t = 0, left = 28, hidden = 0; t < 160 && left > 0; t++, left -= asked) {
    if (t) usleep(SETTLE_US);
    rebuild_spaces();
    int i = sp_by_sid(sid);
    hidden = i >= 0 && !g_sp[i].visible ? hidden + 1 : 0;
    if (hidden == 2) return true;
    // SA 0x02 switches without animation or focus change.
    if (i >= 0 && g_sp[i].visible && !asked) asked = yabai_sa_space_switch(to);
  }
  return false;
}

// yabai's payload releases an autoreleased array when it moves a visible space, which crashes Dock (osax/payload.m
// space_move), so a space is off screen while it moves.
static int hide_to_move(uint64_t sid, uint64_t to, char* err, size_t errsz) {
  bool hidden = leave_space(sid, to);
  int i = sp_by_sid(sid);
  if (!hidden || i < 0) snprintf(err, errsz, "the space did not leave the screen");
  else if (!yabai_agrees(i)) snprintf(err, errsz, "yabai out of sync");
  else return i;
  return -1;
}

bool reorder_space(int i, int to, char* err, size_t errsz) {
  uint64_t sid = g_sp[i].sid, to_sid = g_sp[to].sid;
  bool shown = g_sp[i].visible, ok = false;
  i = hide_to_move(sid, to_sid, err, errsz);
  if (i >= 0) {
    to = sp_by_sid(to_sid);
    if (to < 0 || !yabai_agrees(to)) snprintf(err, errsz, "yabai out of sync");
    else ok = yabai_cmdf(err, errsz, "space %d --move %d", g_sp[i].mc, g_sp[to].mc);
  }
  // yabai may still carry out a command it did not answer, so the space then stays off screen.
  if (shown && !yabai_silent()) yabai_sa_space_switch(sid);
  rebuild_spaces();
  return ok;
}

// Another space on i's display that can be shown instead of it, or -1.
static int stand_in(int i) {
  for (int j = 0; j < g_nsp; j++)
    if (j != i && g_sp[j].display == g_sp[i].display && !g_sp[j].fullscreen) return j;
  return -1;
}

bool carry_space(int i, int display, char* err, size_t errsz) {
  int other = stand_in(i);
  if (other < 0) { snprintf(err, errsz, "refused: last on its display"); return false; }
  i = hide_to_move(g_sp[i].sid, g_sp[other].sid, err, errsz);
  return i >= 0 && yabai_cmdf(err, errsz, "space %d --display %d", g_sp[i].mc, display);
}

// Destroy by sid inside the Dock; avoids yabai's lagging space index map.
bool destroy_space_to(int i, uint64_t fallback_sid, char* err, size_t errsz) {
  uint64_t sid = g_sp[i].sid;
  int fallback = stand_in(i);
  if (SLSSpaceGetType(g_cid, sid) != 0 || fallback < 0) {
    snprintf(err, errsz, "refused: not a user space or last on its display");
    return false;
  }
  uint64_t to_sid = fallback_sid ? fallback_sid : g_sp[fallback].sid;
  if (!leave_space(sid, to_sid)) { snprintf(err, errsz, "the space did not leave the screen"); return false; }
  for (int t = 0; t < 5; t++) {
    int w = 0;
    while (!yabai_sa_space_destroy(sid)) {
      if (++w > 20) { snprintf(err, errsz, "sa socket"); return false; }
      usleep(100000);
    }
    for (int p = 0, gone = 0; p < 14; p++) {
      if (p) usleep(SETTLE_US);
      rebuild_spaces();
      gone = sp_by_sid(sid) < 0 ? gone + 1 : 0;
      if (gone == 2) return true;
    }
  }
  snprintf(err, errsz, "sid %llu survived destroy", (unsigned long long)sid);
  return false;
}

bool destroy_space(int i, char* err, size_t errsz) {
  return destroy_space_to(i, 0, err, errsz);
}

void move_window(uint32_t wid, int i) {
  yabai_sa_window_to_space(g_sp[i].sid, wid);
}

// Confirm yabai's index maps to g_sp[i].uuid before issuing an index-based call.
bool yabai_agrees(int i) {
  char idx[16], out[8192], got[40];
  snprintf(idx, sizeof(idx), "%d", g_sp[i].mc);
  const char* qv[] = {"query", "--spaces", "--space", idx};
  for (int t = 0; t < 32; t++) {
    if (yabai_query(out, sizeof(out), 4, qv)
        && yabai_parse_space_uuid(out, strlen(out), got, sizeof(got))
        && strcmp(got, g_sp[i].uuid) == 0)
      return true;
    if (yabai_silent()) return false;
    usleep(25000);
  }
  logln("yabai index %d is not %.8s, refusing", g_sp[i].mc, g_sp[i].uuid);
  return false;
}

const char* name_for_uuid(const char* uuid) {
  for (int i = 0; i < g_nnames; i++)
    if (strcmp(g_names[i].uuid, uuid) == 0) return g_names[i].name;
  return NULL;
}

static bool g_names_unsaved = false;
static bool g_names_unread = false; // the file is there but could not be read, so saving would lose what it holds

bool names_known(void) { return !g_names_unread; }

static bool names_save(void) {
  char buf[MAX_NAMES * sizeof(struct name_entry) + 1];
  buf[0] = '\0';
  size_t off = 0;
  for (int i = 0; i < g_nnames; i++)
    buf_appendf(buf, sizeof(buf), &off, "%s=%s\n", g_names[i].uuid, g_names[i].name);
  bool ok = !g_names_unread && file_replace(g_names_path, buf);
  if (!ok && !g_names_unsaved)
    logln("names: cannot save %s: %s", g_names_path, g_names_unread ? "it could not be read" : strerror(errno));
  if (ok && g_names_unsaved) logln("names: saved %s", g_names_path);
  g_names_unsaved = !ok;
  return ok;
}

bool names_set(const char* uuid, const char* name) {
  char id[40]; // uuid may point into g_sp, which is read again here
  snprintf(id, sizeof(id), "%s", uuid);
  // A full table drops the name of a space that is not listed.
  if (g_nnames == MAX_NAMES && name && *name && !name_for_uuid(id) && !settled_spaces()) return false;
  if (names_put(g_names, &g_nnames, id, name, g_sp, g_nsp)) names_save();
  return !g_names_unsaved;
}

void names_retry_save(void) {
  if (g_names_unread) names_load_or_migrate();
  if (g_names_unsaved) names_save();
}

void names_load_or_migrate(void) {
  FILE* f = fopen(g_names_path, "r");
  if (!f && errno != ENOENT) {
    if (!g_names_unread) logln("names: cannot read %s: %s", g_names_path, strerror(errno));
    g_names_unread = true;
    return;
  }
  g_names_unread = false;
  if (f) {
    char line[128];
    while (g_nnames < MAX_NAMES && fgets(line, sizeof(line), f)) {
      char* eq = strchr(line, '=');
      char* nl = strchr(line, '\n');
      if (nl) *nl = '\0';
      if (!eq || eq - line >= 40) continue;
      *eq = '\0';
      if (name_for_uuid(line)) continue; // given while the file could not be read
      snprintf(g_names[g_nnames].uuid, sizeof(g_names[g_nnames].uuid), "%s", line);
      snprintf(g_names[g_nnames].name, sizeof(g_names[g_nnames].name), "%s", eq + 1);
      g_nnames++;
    }
    fclose(f);
    logln("names: loaded %d from %s", g_nnames, g_names_path);
    return;
  }
  f = fopen(g_old_names_path, "r");
  if (!f) return;
  char line[128];
  int migrated = 0;
  while (g_nnames < MAX_NAMES && fgets(line, sizeof(line), f)) {
    int idx;
    char nm[64];
    if (sscanf(line, "%d=%63[^\n]", &idx, nm) != 2) continue;
    int i = sp_by_mc(idx);
    if (i < 0 || g_sp[i].num == 0) continue;
    snprintf(g_names[g_nnames].uuid, sizeof(g_names[g_nnames].uuid), "%s", g_sp[i].uuid);
    snprintf(g_names[g_nnames].name, sizeof(g_names[g_nnames].name), "%s", nm);
    g_nnames++;
    migrated++;
  }
  fclose(f);
  if (migrated) {
    names_save();
    logln("names: migrated %d entries from %s", migrated, g_old_names_path);
  }
}

bool app_is_running(const char* app) {
  for (int i = 0; i < g_nwin; i++)
    if (strcmp(g_win[i].app, app) == 0) return true;
  return false;
}

const char* badge_for_app(const char* app) {
  for (int i = 0; i < g_nbadges; i++)
    if (strcmp(g_badges[i].app, app) == 0) return g_badges[i].label;
  return "";
}

void refresh_badges(void) {
  struct badge next[8];
  memset(next, 0, sizeof(next));
  int n = 0;
  struct dock_badge dock[64];
  int nd = sls_dock_badges(dock, 64);
  for (int i = 0; i < g_nsp && n < 8; i++) {
    if (g_sp[i].num == 0) continue;
    const char* nm = name_for_uuid(g_sp[i].uuid);
    if (!nm || !app_is_running(nm)) continue;
    bool seen = false;
    for (int j = 0; j < n; j++) if (strcmp(next[j].app, nm) == 0) seen = true;
    if (seen) continue;
    snprintf(next[n].app, sizeof(next[n].app), "%s", nm);
    for (int j = 0; j < nd; j++) {
      if (strcmp(dock[j].title, nm) == 0) {
        snprintf(next[n].label, sizeof(next[n].label), "%s", dock[j].label);
        break;
      }
    }
    n++;
  }
  memcpy(g_badges, next, sizeof(next[0]) * (size_t)n);
  g_nbadges = n;
}

void theater_sync_spaces(void) {
  int i = 0;
  while (i < g_ntheater) {
    int si = sp_by_uuid(g_theater[i].uuid);
    if (si < 0) {
      logln("theater: pruning destroyed space %.8s", g_theater[i].uuid);
      workspace_backdrop_destroy(g_theater[i].panel);
      for (int k = i; k + 1 < g_ntheater; k++) g_theater[k] = g_theater[k + 1];
      g_ntheater--;
      continue;
    }
    workspace_backdrop_resize(g_theater[i].panel, g_sp[si].display_id);
    i++;
  }
}

#define PIN_TRACK_MS 16

static bool pin_rect_same(struct rect a, struct rect b) {
  return fabs(a.x - b.x) < 0.5 && fabs(a.y - b.y) < 0.5
      && fabs(a.w - b.w) < 0.5 && fabs(a.h - b.h) < 0.5;
}

static void pin_track_tick(uint64_t gen) {
  if (gen != g_pin_timer_gen || g_npinned == 0) return;
  pin_borders_sync();
  if (g_npinned == 0) return;
  spacesd_after_ms(PIN_TRACK_MS, ^{ pin_track_tick(gen); });
}

void pin_border_add(uint32_t wid) {
  if (wid == 0) return;
  bool was_empty = (g_npinned == 0);
  struct pin_entry* e = pin_add(g_pinned, &g_npinned, MAX_PINNED, wid);
  if (!e) return;
  CGRect f = CGRectZero;
  bool on = false;
  const char* col = g_cfg.colors.sel_bg[0] ? g_cfg.colors.sel_bg : COL_SEL_BG;
  if (sls_window_live_state(wid, &f, &on)) {
    e->frame = (struct rect){f.origin.x, f.origin.y, f.size.width, f.size.height};
    e->visible = on;
    snprintf(e->color, sizeof(e->color), "%s", col);
    if (!e->panel) {
      e->panel = workspace_pin_border_create(e->frame.x, e->frame.y, e->frame.w, e->frame.h, col);
      if (!on) workspace_pin_border_update(e->panel, e->frame.x, e->frame.y, e->frame.w, e->frame.h, false, col);
    } else {
      workspace_pin_border_update(e->panel, e->frame.x, e->frame.y, e->frame.w, e->frame.h, on, col);
    }
  }
  if (was_empty && g_npinned > 0) {
    uint64_t gen = ++g_pin_timer_gen;
    spacesd_after_ms(PIN_TRACK_MS, ^{ pin_track_tick(gen); });
  }
}

void pin_border_remove(uint32_t wid) {
  struct pin_entry ent;
  if (!pin_remove(g_pinned, &g_npinned, wid, &ent)) return;
  workspace_pin_border_destroy(ent.panel);
  if (g_npinned == 0) g_pin_timer_gen++;
}

void pin_borders_sync(void) {
  const char* col = g_cfg.colors.sel_bg[0] ? g_cfg.colors.sel_bg : COL_SEL_BG;
  int i = 0;
  while (i < g_npinned) {
    CGRect f = CGRectZero;
    bool on = false;
    if (!sls_window_live_state(g_pinned[i].wid, &f, &on)) {
      logln("pin: pruning closed window %u", g_pinned[i].wid);
      workspace_pin_border_destroy(g_pinned[i].panel);
      for (int k = i; k + 1 < g_npinned; k++) g_pinned[k] = g_pinned[k + 1];
      g_npinned--;
      continue;
    }
    struct rect cur = {f.origin.x, f.origin.y, f.size.width, f.size.height};
    if (!g_pinned[i].panel) {
      g_pinned[i].frame = cur;
      g_pinned[i].visible = on;
      snprintf(g_pinned[i].color, sizeof(g_pinned[i].color), "%s", col);
      g_pinned[i].panel = workspace_pin_border_create(cur.x, cur.y, cur.w, cur.h, col);
      if (!on) workspace_pin_border_update(g_pinned[i].panel, cur.x, cur.y, cur.w, cur.h, false, col);
    } else if (!pin_rect_same(g_pinned[i].frame, cur) || g_pinned[i].visible != on
               || strcmp(g_pinned[i].color, col) != 0) {
      g_pinned[i].frame = cur;
      g_pinned[i].visible = on;
      snprintf(g_pinned[i].color, sizeof(g_pinned[i].color), "%s", col);
      workspace_pin_border_update(g_pinned[i].panel, cur.x, cur.y, cur.w, cur.h, on, col);
    }
    i++;
  }
  if (g_npinned == 0) g_pin_timer_gen++;
}

// Drop borders for windows unpinned outside spacesd (e.g. direct yabai CLI).
void pin_borders_reconcile(void) {
  int i = 0;
  while (i < g_npinned) {
    bool seen = false, sticky = false;
    for (int w = 0; w < g_nwin; w++) {
      if (g_win[w].wid != g_pinned[i].wid) continue;
      seen = true;
      if (g_win[w].sticky) sticky = true;
    }
    if (seen && !sticky) {
      logln("pin: pruning unpinned window %u", g_pinned[i].wid);
      workspace_pin_border_destroy(g_pinned[i].panel);
      for (int k = i; k + 1 < g_npinned; k++) g_pinned[k] = g_pinned[k + 1];
      g_npinned--;
      continue;
    }
    i++;
  }
  if (g_npinned == 0) g_pin_timer_gen++;
}

void sweep_windows(void) { if (rebuild_windows()) pin_borders_reconcile(); }
