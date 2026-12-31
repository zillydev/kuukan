// Runs the real state.c, actions.c and mirror.c against a fake window server, Dock and yabai, whose space list can
// miss a space or a type for a few reads, as macOS's does while spaces come and go.
#include <Block.h>
#include <CoreFoundation/CoreFoundation.h>
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/actions.h"
#include "../src/autofocus.h"
#include "../src/bar.h"
#include "../src/mirror.h"
#include "../src/papp.h"
#include "../src/reload.h"
#include "../src/render.h"
#include "../src/skylight.h"
#include "../src/state.h"
#include "../src/workspace.h"
#include "../src/yabai_ipc.h"

int g_cid = 1;
// What state.c turns into display ids 1 and 2.
#define DISPLAY_ONE CFSTR("Main")
#define DISPLAY_TWO CFSTR("00000000-0000-0000-0000-000000000002")

// ---- The desktop ----
struct vspace { uint64_t sid; char uuid[40]; int display; int type; bool visible; };
static struct vspace v_sp[MAX_SPACES];
static int v_nsp, v_ndisp;
struct vwin { uint32_t wid; uint64_t sid; bool sticky; bool above; bool fullscreen; bool tiled; bool offscreen; };
static struct vwin v_win[32];
static int v_nwin;
static uint64_t v_next_sid, v_active;
static int v_dock_crashes, v_destroys;
#define EVERY_WID UINT32_MAX
static uint32_t v_stuck_wid;
#define MAX_SIDS 1024
static bool v_may_mirror[MAX_SIDS]; // by sid: made as a mirror, or on display 2 at some time
static uint64_t v_step_sid;         // spaces with a higher sid were made since the last event or timer began
static void (*v_after_step)(void);

// ---- What a macOS call gets wrong ----
static uint64_t v_untyped_sid;
static bool v_swapped;
enum fault_kind {
  F_NONE, F_MISSING, F_UNTYPED, F_WRONG_TYPE, F_WRONG_DISPLAY, F_NO_LIST, F_ONE_DISPLAY, F_CURRENT, F_ACTIVE,
  F_CALL_TYPE, F_NO_WINDOWS, F_NO_QUERY, F_NO_ITERATOR, F_KINDS
};
static const char* const FAULTS[F_KINDS] = {
  "no fault", "space missing", "space untyped", "wrong type", "wrong display", "no list", "one display", "wrong current space",
  "wrong active space", "wrong SLSSpaceGetType", "no window list", "no window query", "no window iterator"
};
// After `after` good answers, wrong for `reads` answers, or if reads is 0 for the 8 ms from the first one.
static struct { enum fault_kind kind; uint64_t sid, until; int after, reads; } v_fault;
static uint64_t v_us;
static int v_faults_hit;
static int v_reads_left = -1; // v_then runs before the list after this many more
static void (*v_then)(void);
static int v_create_lag; // lists that still lack a space yabai has just made

static bool wrong(enum fault_kind kind) {
  if (v_fault.kind != kind) return false;
  if (v_fault.after > 0) { v_fault.after--; return false; }
  if (v_fault.reads > 0) {
    if (--v_fault.reads == 0) v_fault.kind = F_NONE;
  } else {
    if (v_fault.until == 0) v_fault.until = v_us + 8000;
    if (v_us >= v_fault.until) { v_fault.kind = F_NONE; return false; }
  }
  v_faults_hit++;
  return true;
}

static bool v_silent, v_is_late; // late: yabai carries out what spacesd gave up on, and it may no longer fit
static char v_hang_on[16], v_late[64];
static int v_moves_until_hang = -1;

static int v_at(uint64_t sid) {
  for (int i = 0; i < v_nsp; i++) if (v_sp[i].sid == sid) return i;
  return -1;
}
static int v_named(const char* uuid) {
  for (int i = 0; i < v_nsp; i++) if (strcmp(v_sp[i].uuid, uuid) == 0) return i;
  return -1;
}
static uint64_t sid_of(const char* uuid) { int i = v_named(uuid); assert(i >= 0); return v_sp[i].sid; }

// Spaces are kept in Mission Control order: display 1's, then display 2's.
static uint64_t v_insert(int display, const char* uuid, bool visible) {
  int at = v_nsp;
  while (at > 0 && v_sp[at - 1].display > display) at--;
  memmove(&v_sp[at + 1], &v_sp[at], sizeof(v_sp[0]) * (size_t)(v_nsp - at));
  v_nsp++;
  v_sp[at] = (struct vspace){.sid = ++v_next_sid, .display = display, .visible = visible};
  snprintf(v_sp[at].uuid, sizeof(v_sp[at].uuid), "%s", uuid);
  assert(v_next_sid < MAX_SIDS);
  v_may_mirror[v_next_sid] = display == 2;
  return v_sp[at].sid;
}
static void v_remove(int i) {
  memmove(&v_sp[i], &v_sp[i + 1], sizeof(v_sp[0]) * (size_t)(v_nsp - i - 1));
  v_nsp--;
}
static void v_show(uint64_t sid) {
  int i = v_at(sid);
  if (i < 0) return;
  for (int j = 0; j < v_nsp; j++) if (v_sp[j].display == v_sp[i].display) v_sp[j].visible = j == i;
}
static void v_move(int from, int to) {
  struct vspace s = v_sp[from];
  v_remove(from);
  memmove(&v_sp[to + 1], &v_sp[to], sizeof(v_sp[0]) * (size_t)(v_nsp - to));
  v_sp[to] = s;
  v_nsp++;
}
static void add_win(uint32_t wid, const char* on) {
  v_win[v_nwin++] = (struct vwin){.wid = wid, .sid = sid_of(on)};
}
static const char* space_of(uint32_t wid) {
  for (int i = 0; i < v_nwin; i++) if (v_win[i].wid == wid) return v_sp[v_at(v_win[i].sid)].uuid;
  return "";
}

// ---- Clock ----
static struct { uint64_t due, seq; void (^block)(void); } v_timers[64];
static int v_ntimers;
static uint64_t v_now, v_seq;
void spacesd_after_ms(int ms, void (^block)(void)) {
  assert(v_ntimers < 64);
  v_timers[v_ntimers].due = v_now + (uint64_t)(ms > 0 ? ms : 0);
  v_timers[v_ntimers].seq = ++v_seq;
  v_timers[v_ntimers++].block = Block_copy(block);
}
static void run_ms(uint64_t ms) {
  uint64_t end = v_now + ms;
  for (;;) {
    int best = -1;
    for (int i = 0; i < v_ntimers; i++)
      if (v_timers[i].due <= end && (best < 0 || v_timers[i].due < v_timers[best].due
          || (v_timers[i].due == v_timers[best].due && v_timers[i].seq < v_timers[best].seq))) best = i;
    if (best < 0) break;
    v_us += (v_timers[best].due - v_now) * 1000;
    v_now = v_timers[best].due;
    void (^b)(void) = v_timers[best].block;
    v_timers[best] = v_timers[--v_ntimers];
    v_step_sid = v_next_sid;
    b();
    Block_release(b);
    if (v_after_step) v_after_step();
  }
  v_us += (end - v_now) * 1000;
  v_now = end;
}
int test_usleep(useconds_t us) { v_us += us; return 0; }
__uint64_t test_clock_ns(clockid_t clock) { (void)clock; return v_us * 1000; }

// ---- SkyLight ----
CGDirectDisplayID CGMainDisplayID(void) { return 1; }
CGDirectDisplayID CGDisplayGetDisplayIDFromUUID(CFUUIDRef uuid) { (void)uuid; return 2; }
CFArrayRef SLSCopyManagedDisplaySpaces(int cid) {
  (void)cid;
  if (v_reads_left >= 0 && v_reads_left-- == 0) v_then();
  uint64_t off = v_fault.sid;
  bool missing = wrong(F_MISSING), untyped = wrong(F_UNTYPED), mistyped = wrong(F_WRONG_TYPE), moved = wrong(F_WRONG_DISPLAY);
  if (wrong(F_NO_LIST)) return NULL;
  int ndisp = wrong(F_ONE_DISPLAY) ? 1 : v_ndisp;
  CFMutableArrayRef out = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
  for (int k = 1; k <= ndisp; k++) {
    int d = v_swapped ? v_ndisp + 1 - k : k;
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int i = 0; i < v_nsp; i++) {
      bool this = v_sp[i].sid == off;
      int on = this && moved && v_ndisp == 2 ? 3 - v_sp[i].display : v_sp[i].display;
      if (on != d || (this && missing)) continue;
      int says = this && mistyped ? 4 - v_sp[i].type : v_sp[i].type;
      CFMutableDictionaryRef e = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
      CFNumberRef sid = CFNumberCreate(NULL, kCFNumberSInt64Type, &v_sp[i].sid);
      CFNumberRef type = CFNumberCreate(NULL, kCFNumberIntType, &says);
      CFStringRef uuid = CFStringCreateWithCString(NULL, v_sp[i].uuid, kCFStringEncodingUTF8);
      CFDictionarySetValue(e, CFSTR("id64"), sid);
      CFDictionarySetValue(e, CFSTR("uuid"), uuid);
      if (v_sp[i].sid != v_untyped_sid && !(this && untyped)) CFDictionarySetValue(e, CFSTR("type"), type);
      CFArrayAppendValue(list, e);
      CFRelease(sid); CFRelease(type); CFRelease(uuid); CFRelease(e);
    }
    CFMutableDictionaryRef disp = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(disp, CFSTR("Display Identifier"), d == 1 ? DISPLAY_ONE : DISPLAY_TWO);
    CFDictionarySetValue(disp, CFSTR("Spaces"), list);
    CFArrayAppendValue(out, disp);
    CFRelease(list); CFRelease(disp);
  }
  return out;
}
uint64_t SLSManagedDisplayGetCurrentSpace(int cid, CFStringRef ident) {
  (void)cid;
  int d = CFEqual(ident, DISPLAY_ONE) ? 1 : 2, off = v_at(v_fault.sid);
  if (off >= 0 && v_sp[off].display == d && wrong(F_CURRENT)) return v_sp[off].sid;
  for (int i = 0; i < v_nsp; i++) if (v_sp[i].display == d && v_sp[i].visible) return v_sp[i].sid;
  return 0;
}
uint64_t SLSGetActiveSpace(int cid) {
  (void)cid;
  uint64_t off = v_fault.sid;
  if (wrong(F_ACTIVE)) return off;
  int i = v_at(v_active);
  if (i >= 0 && !v_sp[i].visible) return SLSManagedDisplayGetCurrentSpace(0, v_sp[i].display == 1 ? DISPLAY_ONE : DISPLAY_TWO);
  return i >= 0 ? v_active : SLSManagedDisplayGetCurrentSpace(0, DISPLAY_ONE);
}
int SLSSpaceGetType(int cid, uint64_t sid) {
  (void)cid;
  int i = v_at(sid), type = i < 0 ? 0 : v_sp[i].type;
  return sid == v_fault.sid && wrong(F_CALL_TYPE) ? (type ? 0 : 3) : type;
}

static uint32_t v_iter[32];
static uint64_t v_iter_tags[32];
static int v_niter, v_iter_at, v_window_lists;
static uint64_t v_iter_sid;
CFArrayRef SLSCopyWindowsWithOptionsAndTags(int cid, uint32_t owner, CFArrayRef spaces, uint32_t options, uint64_t* set, uint64_t* clear) {
  (void)cid; (void)owner; (void)options; (void)set; (void)clear;
  v_window_lists++;
  uint64_t sid = 0;
  CFNumberGetValue(CFArrayGetValueAtIndex(spaces, 0), kCFNumberSInt64Type, &sid);
  if (sid == v_fault.sid && wrong(F_NO_WINDOWS)) return NULL;
  int si = v_at(sid);
  if (si < 0) return NULL; // as macOS 27 does; a space without windows gets an empty array
  v_iter_sid = sid;
  CFMutableArrayRef out = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
  v_niter = 0;
  for (int i = 0; i < v_nwin; i++) {
    int wi_sp = v_at(v_win[i].sid);
    bool on = v_win[i].sid == sid || (v_win[i].sticky && si >= 0 && wi_sp >= 0 && v_sp[si].display == v_sp[wi_sp].display);
    if (!on) continue;
    v_iter[v_niter] = v_win[i].wid;
    v_iter_tags[v_niter] = 1ULL | (v_win[i].sticky ? SLS_WINDOW_TAG_STICKY : 0);
    v_niter++;
    CFArrayAppendValue(out, CFSTR("window"));
  }
  return out;
}
CFTypeRef SLSWindowQueryWindows(int cid, CFArrayRef windows, int count) {
  (void)cid; (void)count;
  return v_iter_sid == v_fault.sid && wrong(F_NO_QUERY) ? NULL : CFRetain(windows);
}
CFTypeRef SLSWindowQueryResultCopyWindows(CFTypeRef q) {
  v_iter_at = -1;
  return v_iter_sid == v_fault.sid && wrong(F_NO_ITERATOR) ? NULL : CFRetain(q);
}
bool SLSWindowIteratorAdvance(CFTypeRef it) { (void)it; return ++v_iter_at < v_niter; }
uint32_t SLSWindowIteratorGetParentID(CFTypeRef it) { (void)it; return 0; }
uint32_t SLSWindowIteratorGetWindowID(CFTypeRef it) { (void)it; return v_iter[v_iter_at]; }
uint64_t SLSWindowIteratorGetTags(CFTypeRef it) { (void)it; return v_iter_tags[v_iter_at]; }
uint64_t SLSWindowIteratorGetAttributes(CFTypeRef it) { (void)it; return 2; }
CGError SLSGetWindowOwner(int cid, uint32_t wid, int* out) { (void)cid; *out = (int)wid; return 0; }
CGError SLSConnectionGetPID(int cid, pid_t* pid) { *pid = 100000 + cid; return 0; }
static CGRect v_frame; // every window's
static uint32_t v_focused;
static uint32_t v_ax_focused;
static bool v_yabai_no_focused;
static int v_frames_set, v_ax_fails;
static bool v_fixed_size, v_rejects_size; // the app keeps its size: accepting a new one, or with an error
static double v_max_h, v_min_w, v_row_h;  // it caps the height, has a least width, or rounds the height down to whole text rows
static bool v_ax_untrusted, v_ax_mute;     // no permission; an app that does not answer
static bool v_no_fullscreen;               // Calculator
static bool v_refuses_fullscreen;          // it can be set, but the app returns an error
static uint32_t v_unknown_wid;             // yabai has no record of it
static uint64_t v_home_sid;                // where the fullscreen window came from
static CGRect v_home_frame;
static CGRect v_shown;                    // what the window server still reports until v_shown_until
static uint64_t v_lag_us, v_shown_until;
CGError SLSGetWindowBounds(int cid, uint32_t wid, CGRect* f) {
  (void)cid; (void)wid;
  *f = v_us < v_shown_until ? v_shown : v_frame;
  return 0;
}

// ---- Dock (the scripting addition) and yabai ----
bool yabai_sa_space_switch(uint64_t sid) { v_show(sid); return true; }
static void (*v_judge)(int i); // sees each space spacesd destroys, just before it goes
bool yabai_sa_space_destroy(uint64_t sid) {
  int i = v_at(sid);
  if (i < 0) return true;
  v_destroys++;
  if (v_judge) v_judge(i);
  int home = 0;
  while (home < v_nsp - 1 && (home == i || v_sp[home].display != v_sp[i].display)) home++;
  for (int w = 0; w < v_nwin; w++) if (v_win[w].sid == sid) v_win[w].sid = v_sp[home].sid;
  v_remove(i);
  return true;
}
static void (*v_judge_window)(uint32_t wid, uint64_t from, uint64_t to); // sees each window spacesd moves, just before
static void (*v_judge_space)(int i, bool carried); // and each space, reordered or carried to the other display
static void move_win(uint32_t wid, uint64_t sid) {
  for (int w = 0; w < v_nwin; w++) {
    if (v_win[w].wid != wid || v_win[w].sid == sid || v_at(sid) < 0) continue;
    if (v_judge_window) v_judge_window(wid, v_win[w].sid, sid);
    if (wid != v_stuck_wid && v_stuck_wid != EVERY_WID) v_win[w].sid = sid;
  }
}
bool yabai_sa_window_to_space(uint64_t sid, uint32_t wid) { move_win(wid, sid); return true; }
bool yabai_sa_window_order(uint32_t wid, int32_t o, uint32_t r) { (void)wid; (void)o; (void)r; return true; }
bool yabai_silent(void) { return v_silent; }
int yabai_display_count(void) { return v_silent ? -1 : v_ndisp; }
bool yabai_query(char* out, size_t n, int argc, const char** argv) {
  if (!v_silent && argc >= 3 && strcmp(argv[1], "--windows") == 0) {
    if (argc >= 4) {
      uint32_t want = (uint32_t)strtoul(argv[3], NULL, 10);
      if (want == v_unknown_wid) return false;
      for (int i = 0; i < v_nwin; i++) {
        if (v_win[i].wid == want) { snprintf(out, n, "%u", want); return true; }
      }
      return false;
    }
    if (v_focused && v_focused != v_unknown_wid && !v_yabai_no_focused) { snprintf(out, n, "%u", v_focused); return true; }
    return false;
  }
  if (v_silent || argc < 4 || strcmp(argv[1], "--spaces") != 0) return false;
  int i = atoi(argv[3]) - 1;
  if (i < 0 || i >= v_nsp) return false;
  snprintf(out, n, "=%s", v_sp[i].uuid);
  return true;
}
bool yabai_parse_space_uuid(const char* js, size_t len, char* out, size_t n) {
  (void)len;
  snprintf(out, n, "%s", js + 1);
  return true;
}
bool yabai_parse_window(const char* js, size_t len, uint32_t* wid, int* space, pid_t* pid) {
  (void)js; (void)len;
  for (int i = 0; i < v_nwin; i++) {
    if (v_win[i].wid != v_focused) continue;
    *wid = v_focused;
    *space = v_at(v_win[i].sid) + 1;
    *pid = 100;
    return true;
  }
  return false;
}
bool yabai_parse_window_detail(const char* js, size_t len, struct yabai_win_info* o) {
  (void)len;
  uint32_t wid = js && *js ? (uint32_t)strtoul(js, NULL, 10) : v_focused;
  *o = (struct yabai_win_info){.wid = wid, .pid = 100, .is_floating = true, .has_frame = true};
  for (int i = 0; i < v_nwin; i++) {
    if (v_win[i].wid != wid) continue;
    o->space = v_at(v_win[i].sid) + 1;
    o->is_sticky = v_win[i].sticky;
    o->is_above = v_win[i].above;
    o->is_native_fullscreen = v_win[i].fullscreen;
    o->is_tiled = v_win[i].tiled;
    break;
  }
  return wid != 0;
}

static const char* v_enter_fullscreen;
static int v_mistype_new = -1; // the list, counted from its creation, that calls v_enter_fullscreen a normal space
static int v_new_display;
static void new_space_listed(void) {
  char uuid[40];
  snprintf(uuid, sizeof(uuid), "new-%llu", (unsigned long long)v_next_sid + 1);
  v_insert(v_new_display, uuid, false);
}
static void yabai_run(const char* cmd) {
  int a, b;
  char uuid[40], arg[32];
  if (sscanf(cmd, "window %d --space %d", &a, &b) == 2) {
    if (b >= 1 && b <= v_nsp) move_win((uint32_t)a, v_sp[b - 1].sid);
    return;
  }
  if (sscanf(cmd, "window %d --sub-layer %31s", &a, arg) == 2) {
    for (int w = 0; w < v_nwin; w++)
      if (v_win[w].wid == (uint32_t)a) v_win[w].above = strcmp(arg, "above") == 0;
    return;
  }
  if (sscanf(cmd, "window %d --toggle %31s", &a, arg) == 2 && strcmp(arg, "sticky") == 0) {
    for (int w = 0; w < v_nwin; w++)
      if (v_win[w].wid == (uint32_t)a) v_win[w].sticky = !v_win[w].sticky;
    return;
  }
  if (strncmp(cmd, "space --create", 14) == 0) {
    int d = 0;
    sscanf(cmd, "space --create %d", &d);
    bool workspace = d == 1;
    if (d < 1 || d > v_ndisp) d = 1;
    if (v_enter_fullscreen) {
      uint64_t f = v_insert(1, v_enter_fullscreen, false);
      v_sp[v_at(f)].type = 4;
      v_enter_fullscreen = NULL;
      if (v_mistype_new >= 0) {
        v_fault.kind = F_WRONG_TYPE;
        v_fault.sid = f;
        v_fault.after = v_mistype_new;
        v_fault.reads = 1;
        v_mistype_new = -1;
      }
    }
    if (v_create_lag > 0) {
      v_reads_left = v_create_lag;
      v_create_lag = 0;
      v_new_display = d;
      v_then = new_space_listed;
      return;
    }
    snprintf(uuid, sizeof(uuid), "new-%llu", (unsigned long long)v_next_sid + 1);
    uint64_t made = v_insert(d, uuid, false);
    if (!workspace) v_may_mirror[made] = true;
  } else if (sscanf(cmd, "space %d --move %d", &a, &b) == 2) {
    if (a > v_nsp || b > v_nsp || v_sp[a - 1].display != v_sp[b - 1].display) return; // carried out too late to make sense
    if (v_sp[a - 1].visible) v_dock_crashes++;
    if (v_judge_space && !v_is_late) v_judge_space(a - 1, false);
    v_move(a - 1, b - 1);
  } else if (sscanf(cmd, "space %d --display %d", &a, &b) == 2) {
    if (a > v_nsp || b > v_ndisp || v_sp[a - 1].display == b) return;
    if (v_sp[a - 1].visible) v_dock_crashes++;
    if (v_judge_space && !v_is_late) v_judge_space(a - 1, true);
    struct vspace s = v_sp[a - 1];
    v_remove(a - 1);
    int i = v_at(v_insert(b, s.uuid, false));
    v_sp[i].sid = s.sid;
    if (!s.visible) return;
    for (i = 0; i < v_nsp; i++) if (v_sp[i].display == s.display) { v_show(v_sp[i].sid); break; }
  }
}
bool yabai_cmdf(char* err, size_t errsz, const char* fmt, ...) {
  char cmd[64];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(cmd, sizeof(cmd), fmt, ap);
  va_end(ap);
  if (err && errsz) err[0] = '\0';
  if (v_silent) { snprintf(err, errsz, "yabai is not answering"); return false; }
  bool counted_out = v_moves_until_hang >= 0 && strstr(cmd, "--move") && v_moves_until_hang-- == 0;
  if (counted_out || (v_hang_on[0] && strstr(cmd, v_hang_on))) {
    snprintf(v_late, sizeof(v_late), "%s", cmd);
    v_silent = true;
    snprintf(err, errsz, "yabai is not answering");
    return false;
  }
  yabai_run(cmd);
  return true;
}
static void yabai_wakes(void) {
  v_silent = false;
  v_hang_on[0] = '\0';
  v_moves_until_hang = -1;
  v_is_late = true;
  yabai_run(v_late);
  v_is_late = false;
  v_late[0] = '\0';
}

// ---- Not under test ----
void render(bool full) { (void)full; }
void render_reset(void) {}
void papp_reset(void) {}
void papp_poll(void) {}
void bar_msg_begin(void) {}
void bar_msg_argf(const char* fmt, ...) { (void)fmt; }
bool bar_msg_flush(void) { return true; }
void config_reload(void) {}
void ccm_sync(void) {}
int ccm_load(const char* p, struct ccm_session* o, int max) { (void)p; (void)o; (void)max; return 0; }
void autofocus_space_sync(void) {}
int sls_dock_badges(struct dock_badge* o, int max) { (void)o; (void)max; return 0; }
bool sls_ax_trusted(void) { return !v_ax_untrusted; }
bool sls_ax_prompt(void) { return true; }
bool sls_window_set_front(uint32_t w) { (void)w; return true; }
uint32_t sls_frontmost_window(const uint32_t* skip, int nskip) { (void)skip; (void)nskip; return 0; }
uint32_t sls_ax_focused_window(pid_t pid) { (void)pid; return v_ax_focused; }
bool sls_window_live_state(uint32_t wid, CGRect* frame, bool* onscreen) {
  for (int i = 0; i < v_nwin; i++) {
    if (v_win[i].wid != wid) continue;
    if (frame) *frame = v_frame;
    if (onscreen) *onscreen = !v_win[i].offscreen;
    return true;
  }
  return false;
}
bool sls_window_is_front(uint32_t w) { (void)w; return true; }
void sls_window_make_key(uint32_t w) { (void)w; }
bool sls_window_ax_focus(pid_t p, uint32_t w) { (void)p; (void)w; return true; }
static bool ax_refuses(void) {
  if (v_ax_fails > 0) { v_ax_fails--; return true; }
  return v_ax_untrusted;
}
bool sls_window_ax_set_frame(pid_t p, uint32_t w, CGRect f) {
  (void)p; (void)w;
  v_frames_set++;
  if (ax_refuses()) return false;
  if (v_fixed_size || v_rejects_size) f.size = v_frame.size;
  if (v_max_h > 0 && f.size.height > v_max_h) f.size.height = v_max_h;
  if (f.size.width < v_min_w) f.size.width = v_min_w;
  if (v_row_h > 0) f.size.height -= fmod(f.size.height, v_row_h);
  v_shown = v_frame;
  v_shown_until = v_us + v_lag_us;
  v_frame = f;
  return true;
}
bool sls_window_ax_resize(pid_t p, uint32_t w, CGRect f) { return !v_rejects_size && sls_window_ax_set_frame(p, w, f); }
bool sls_window_ax_set_origin(pid_t p, uint32_t w, CGPoint o) {
  (void)p; (void)w;
  if (ax_refuses()) return false;
  v_frame.origin = o;
  return true;
}
enum ax_fullscreen sls_window_ax_fullscreen(pid_t p, uint32_t w) {
  (void)p;
  if (v_ax_untrusted || v_ax_mute) return AX_FULLSCREEN_UNKNOWN;
  if (v_no_fullscreen) return AX_FULLSCREEN_NONE;
  for (int i = 0; i < v_nwin; i++)
    if (v_win[i].wid == w) return v_win[i].fullscreen ? AX_FULLSCREEN_ON : AX_FULLSCREEN_OFF;
  return AX_FULLSCREEN_UNKNOWN;
}
// The window's new space comes right after its old one, and is gone again when it leaves.
bool sls_window_ax_set_fullscreen(pid_t p, uint32_t wid, bool on) {
  (void)p;
  if (v_refuses_fullscreen || ax_refuses()) return false;
  int w = 0;
  while (v_win[w].wid != wid) w++;
  assert(v_win[w].fullscreen != on);
  v_win[w].fullscreen = on;
  if (on) {
    v_home_sid = v_win[w].sid;
    v_home_frame = v_frame;
    int home = v_at(v_home_sid);
    uint64_t sid = v_insert(v_sp[home].display, "F", false);
    v_sp[v_at(sid)].type = 4;
    v_move(v_at(sid), home + 1);
    v_win[w].sid = sid;
    v_frame = CGRectMake(0, 0, 1500, 900);
  } else {
    v_remove(v_at(v_win[w].sid));
    v_win[w].sid = v_home_sid;
    v_frame = v_home_frame;
  }
  v_show(v_active = v_win[w].sid);
  return true;
}
char* workspace_copy_app_name(pid_t p) { (void)p; return NULL; }
bool workspace_activate_app(const char* n) { (void)n; return true; }
pid_t workspace_pid_for_app(const char* n) { (void)n; return 0; }
pid_t workspace_frontmost_pid(void) { return v_ax_focused ? 100 : 0; }
bool workspace_activate_pid(pid_t p) { (void)p; return true; }
bool workspace_display_bounds(uint32_t d, double* x, double* y, double* w, double* h) {
  *x = d == 2 ? -2001 : 0;
  *y = d == 2 ? -100 : 0;
  *w = d == 2 ? 2001 : 1500;
  *h = d == 2 ? 1100 : 900;
  return true;
}
void* workspace_backdrop_create(uint32_t d, uint32_t* w) { (void)d; *w = 0; return NULL; }
void workspace_backdrop_resize(void* p, uint32_t d) { (void)p; (void)d; }
void workspace_backdrop_destroy(void* p) { (void)p; }
static int v_pin_borders_live, v_pin_border_updates;
static bool v_pin_border_visible;
static CGRect v_pin_border_rect;
void* workspace_pin_border_create(double x, double y, double w, double h, const char* c) {
  (void)c;
  v_pin_borders_live++;
  v_pin_border_visible = true;
  v_pin_border_rect = CGRectMake(x, y, w, h);
  return (void*)(uintptr_t)v_pin_borders_live;
}
void workspace_pin_border_update(void* p, double x, double y, double w, double h, bool vis, const char* c) {
  (void)p; (void)c;
  v_pin_border_updates++;
  v_pin_border_visible = vis;
  v_pin_border_rect = CGRectMake(x, y, w, h);
}
void workspace_pin_border_destroy(void* p) { if (p) v_pin_borders_live--; }

// ---- Tests ----
static char dir[] = "/tmp/spacesd_world_XXXXXX";
static char v_reply[512];

static const char* order(void) {
  static char out[512];
  out[0] = '\0';
  size_t off = 0;
  for (int i = 0; i < v_nsp; i++)
    buf_appendf(out, sizeof(out), &off, "%s%s", i == 0 ? "" : v_sp[i].display != v_sp[i - 1].display ? " | " : " ",
                v_sp[i].uuid[0] ? v_sp[i].uuid : "()");
  return out;
}
static void expect(const char* what, const char* got, const char* want) {
  if (strcmp(got, want) == 0) return;
  fprintf(stderr, "FAIL  world: %s\n  want %s\n  got  %s\n", what, want, got);
  abort();
}
static const char* saved(const char* path) {
  static char got[8192];
  FILE* f = fopen(path, "r");
  got[f ? fread(got, 1, sizeof(got) - 1, f) : 0] = '\0';
  if (f) fclose(f);
  return got;
}
static const char* run(int argc, const char* a, const char* b) {
  char* argv[] = {(char*)a, (char*)b};
  handle_command(argc, argv, v_reply, sizeof(v_reply));
  return v_reply;
}

// P is the pinned space; A, B and C are workspaces with mirrors a, b and c, and only the pairs of A and B hold windows.
static void world(void) {
  for (int i = 0; i < v_ntimers; i++) Block_release(v_timers[i].block);
  v_ntimers = v_nsp = v_nwin = g_nnames = v_dock_crashes = v_destroys = 0;
  g_ntheater = g_npinned = v_pin_borders_live = v_pin_border_updates = 0;
  v_pin_border_visible = false;
  v_now = v_seq = v_next_sid = v_untyped_sid = 0;
  v_fault.kind = F_NONE;
  v_reads_left = v_mistype_new = -1;
  v_create_lag = 0;
  memset(v_may_mirror, 0, sizeof(v_may_mirror));
  v_stuck_wid = v_focused = v_ax_focused = 0;
  v_yabai_no_focused = false;
  v_frame = CGRectMake(0, 40, 500, 400);
  v_frames_set = v_ax_fails = 0;
  v_fixed_size = v_rejects_size = false;
  v_max_h = v_min_w = v_row_h = 0;
  v_ax_untrusted = v_ax_mute = v_no_fullscreen = v_refuses_fullscreen = false;
  v_unknown_wid = 0;
  v_lag_us = v_shown_until = 0;
  v_swapped = v_silent = false;
  v_hang_on[0] = v_late[0] = '\0';
  v_ndisp = 2;
  unlink(g_pairs_path);
  unlink(g_names_path);
  const char* d1[] = {"P", "A", "B", "C"};
  const char* d2[] = {"a", "b", "c"};
  for (int i = 0; i < 4; i++) v_insert(1, d1[i], i == 1);
  for (int i = 0; i < 3; i++) v_insert(2, d2[i], i == 0);
  add_win(1, "A");
  add_win(2, "b");
  v_active = sid_of("A");
  rebuild_spaces();
  mirror_init_displays(2);
  names_set("C", "mail");
  full_resync("startup");
  mirrors_persist();
  run_ms(10000);
  expect("start", order(), "P A B C | a b c");
  expect("pairs at start", saved(g_pairs_path), "a A\nb B\nc C\n");
  v_destroys = 0;
}
// Sync events over 20 s, the way a busy desktop sends them.
static void settle(void) {
  for (int i = 0; i < 20; i++) { schedule_sync(); run_ms(1000); }
}
// What spacesd.c's 5 s timer does to the state under test.
static void five_second_sweep(void) {
  sweep_windows();
  snapshot_mirror_windows();
  names_retry_save();
}
static void keep_sweeping(void) {
  five_second_sweep();
  spacesd_after_ms(5000, ^{ keep_sweeping(); });
}
static void fault(enum fault_kind kind, const char* uuid, int after, int reads) {
  v_fault.kind = kind;
  v_fault.sid = sid_of(uuid);
  v_fault.until = 0;
  v_fault.after = after;
  v_fault.reads = reads;
}

static void after_reads(int n, void (*what)(void)) {
  v_reads_left = n;
  v_then = what;
}
static void a_leaves(void) { v_remove(v_named("A")); }

static void test_move(void) {
  // X has no mirror, so ranks pair every other workspace with the wrong one; the mirrors on record go along.
  world();
  v_insert(1, "X", false);
  v_move(v_named("X"), 1);
  v_show(v_active = sid_of("B"));
  expect("move by record", run(2, "move", "right"), "ok");
  run_ms(5000);
  expect("move by record", order(), "P X A C B | a c b");

  world();
  expect("move", run(2, "move", "right"), "ok");
  run_ms(5000);
  expect("move", order(), "P B A C | b a c");
  assert(v_sp[v_named("A")].visible && v_sp[v_named("a")].visible);
  expect("move back", run(2, "move", "left"), "ok");
  run_ms(5000);
  expect("move back", order(), "P A B C | a b c");
  assert(v_dock_crashes == 0);

  // yabai carries out the move after spacesd gave up on it: the mirrors follow once it answers.
  snprintf(v_hang_on, sizeof(v_hang_on), "--move");
  assert(strncmp(run(2, "move", "right"), "err: move", 9) == 0);
  run_ms(3000);
  yabai_wakes();
  settle();
  expect("late move", order(), "P B A C | b a c");
  assert(v_destroys == 0 && v_dock_crashes == 0);

  // Only the primary moved, and the display reconfigures before the mirrors are put right.
  world();
  v_moves_until_hang = 1;
  run(2, "move", "right");
  on_display_reconfig(2, 0, NULL);
  run_ms(1000);
  v_late[0] = '\0'; // this one yabai lost
  yabai_wakes();
  settle();
  expect("half a move", order(), "P B A C | b a c");
  expect("half a move", saved(g_pairs_path), "b B\na A\nc C\n");
  printf("ok    world: a move keeps the visible space off screen, and a late one is followed by the mirrors\n");
}

static void test_create(void) {
  // A space missing from a read while another is created is neither new nor in the way.
  for (int after = 0; after < 8; after++) {
    for (int reads = 1; reads <= 2; reads++) {
      world();
      add_win(3, "C");
      fault(F_MISSING, "C", after, reads);
      run(2, "create", "notes");
      settle();
      assert(v_named("C") >= 0 && strcmp(space_of(3), "C") == 0);
      expect("C's name", name_for_uuid("C"), "mail");
      assert(v_destroys == 0);
    }
  }
  world();
  v_enter_fullscreen = "F";
  run(2, "create", "notes");
  assert(name_for_uuid("F") == NULL);
  for (int i = 0; i < g_nnames; i++) if (strcmp(g_names[i].name, "notes") == 0) assert(strncmp(g_names[i].uuid, "new-", 4) == 0);
  assert(v_named("F") >= 0);

  // The new space is listed late, and one list before that calls F a normal space.
  for (int after = 0; after < 8; after++) {
    world();
    v_enter_fullscreen = "F";
    v_create_lag = 3;
    v_mistype_new = after;
    run(2, "create", "notes");
    assert(name_for_uuid("F") == NULL);
    settle();
    assert(v_named("F") >= 0 && v_destroys == 0);
  }
  printf("ok    world: create takes no returning or fullscreen space for the new one\n");
}

static void test_destroy(void) {
  world();
  add_win(3, "a");
  expect("alt+w", run(1, "destroy", NULL), "ok");
  settle();
  assert(v_named("A") < 0 && v_named("a") < 0 && strcmp(space_of(3), "B") == 0);

  for (int after = 0; after < 10; after++) {
    world();
    v_active = sid_of("C");
    v_show(v_active);
    fault(F_MISSING, "C", after, 1);
    run(1, "destroy", NULL);
    settle();
    // Either the workspace went with its name and its mirror, or all three are still there.
    bool there = v_named("C") >= 0;
    assert(there == (name_for_uuid("C") != NULL) && there == (v_named("c") >= 0));
    assert(v_named("A") >= 0 && v_named("B") >= 0 && v_named("a") >= 0 && v_named("b") >= 0);
  }

  // A window that will not leave the mirror keeps it alive, last on its display where it pairs with nothing.
  world();
  add_win(3, "a");
  v_stuck_wid = 3;
  run(1, "destroy", NULL);
  settle();
  expect("stuck window", order(), "P B C | b c a");
  expect("stuck window", space_of(3), "a");
  v_nwin--;
  settle();
  expect("window closed", order(), "P B C | b c");
  printf("ok    world: destroy keeps names, windows and mirrors through a missed read and a stuck window\n");
}

static void test_sweep(void) {
  const char* all[] = {"P", "A", "B", "C", "a", "b", "c"};
  for (int k = 0; k < 7; k++) {
    for (int reads = 1; reads <= 4; reads++) {
      world();
      fault(F_MISSING, all[k], 0, reads);
      settle();
      expect("missed read", order(), "P A B C | a b c");
      expect("missed read", saved(g_pairs_path), "a A\nb B\nc C\n");
    }
  }

  // C is missing long enough for two lists to agree, and no event follows to correct that; the last look has it again.
  for (int reads = 1; reads <= 6; reads++) {
    world();
    fault(F_MISSING, "C", 0, reads);
    schedule_sync();
    run_ms(4000);
    expect("missing for a while", order(), "P A B C | a b c");
  }

  // Leaving fullscreen: the dying space is listed without a type, on either display.
  for (int d = 1; d <= 2; d++) {
    world();
    int i = v_at(v_insert(d, "F", false));
    v_untyped_sid = v_sp[i].sid;
    v_move(i, v_named(d == 1 ? "A" : "a") + 1);
    settle();
    expect("no type", saved(g_pairs_path), "a A\nb B\nc C\n");
    v_remove(v_named("F"));
    settle();
    expect("no type", order(), "P A B C | a b c");
  }

  // The user deletes B in Mission Control: its own mirror goes, not the last one.
  world();
  v_nwin = 1;
  v_remove(v_named("B"));
  settle();
  expect("B deleted", order(), "P A C | a c");
  expect("B deleted", saved(g_pairs_path), "a A\nc C\n");

  // With a window on that mirror it stays, out of the way of the others.
  world();
  v_remove(v_named("B"));
  settle();
  expect("B deleted, b in use", order(), "P A C | a c b");

  // The user drags a workspace to the other display; nothing there is spare.
  world();
  v_nwin = 0;
  v_sp[v_named("C")].display = 2;
  settle();
  assert(v_nsp == 7 && v_destroys == 0);
  printf("ok    world: only a mirror whose workspace is gone for good is swept\n");
}

static void test_displays(void) {
  // The displays trade places in the list: nothing can be told apart by position, so nothing is destroyed.
  world();
  v_swapped = true;
  on_display_reconfig(2, 0, NULL);
  run_ms(120000);
  settle();
  assert(v_nsp == 7 && v_destroys == 0);
  expect("swapped", saved(g_pairs_path), "a A\nb B\nc C\n");

  // The first space macOS made has an empty UUID, and can be a workspace once the user has moved it.
  world();
  v_sp[v_named("A")].uuid[0] = '\0';
  settle();
  expect("empty UUID", saved(g_pairs_path), "a first\nb B\nc C\n");
  add_win(3, "a");
  add_win(4, "B");
  v_ndisp = 1;
  for (int i = 0; i < v_nsp; i++) { v_sp[i].display = 1; v_sp[i].visible = i == 1; }
  on_display_reconfig(2, 0, NULL);
  run_ms(20000);
  expect("unplug", order(), "P () B C");
  assert(strcmp(space_of(3), "") == 0 && strcmp(space_of(2), "B") == 0 && strcmp(space_of(4), "B") == 0);

  // A named workspace is never taken for a mirror, even if the record says so.
  world();
  v_ndisp = 1;
  for (int i = 0; i < v_nsp; i++) { v_sp[i].display = 1; v_sp[i].visible = i == 1; }
  FILE* f = fopen(g_pairs_path, "w");
  assert(f && fputs("C A\nb B\n", f) >= 0 && fclose(f) == 0);
  add_win(3, "C");
  on_display_reconfig(2, 0, NULL);
  run_ms(20000);
  assert(v_named("C") >= 0 && strcmp(space_of(3), "C") == 0 && v_named("b") < 0);

  // Unplugged during a connect and plugged in again much later, the connect starts afresh.
  world();
  v_ndisp = 1;
  for (int i = 0; i < v_nsp; i++) { v_sp[i].display = 1; v_sp[i].visible = i == 1; }
  on_display_reconfig(2, 0, NULL);
  run_ms(20000);
  expect("unplugged", order(), "P A B C");
  for (int round = 0; round < 2; round++) {
    v_ndisp = 2;
    v_insert(2, round ? "z" : "y", true);
    on_display_reconfig(2, 0, NULL);
    run_ms(round ? 20000 : 1900);
    if (round) break;
    v_ndisp = 1;
    v_remove(v_named("y"));
    for (int i = 0; i < v_nsp; i++) v_sp[i].display = 1;
    on_display_reconfig(2, 0, NULL);
    run_ms(56000);
    expect("unplugged part way", order(), "P A B C");
  }
  int mirrors, workspaces = count_workspaces(g_sp, g_nsp, &mirrors);
  assert(workspaces == 3 && mirrors == 3 && v_sp[4].display == 2 && strcmp(v_sp[4].uuid, "z") == 0);

  // yabai carries a new mirror over only after spacesd gave up on it.
  world();
  v_remove(v_named("c"));
  snprintf(v_hang_on, sizeof(v_hang_on), "--display");
  on_display_reconfig(2, 0, NULL);
  run_ms(4000);
  yabai_wakes();
  run_ms(60000);
  workspaces = count_workspaces(g_sp, g_nsp, &mirrors);
  assert(workspaces == 3 && mirrors == 3 && v_named("C") >= 0 && v_named("a") >= 0 && v_named("b") >= 0);
  printf("ok    world: swapped displays, an empty UUID, unplugs and a late yabai cost no space or window\n");
}

static void unplug_for(uint64_t ms) {
  v_ndisp = 1;
  for (int i = 0; i < v_nsp; i++) { v_sp[i].display = 1; v_sp[i].visible = i == 1; }
  on_display_reconfig(2, 0, NULL);
  run_ms(ms);
}
static void unplug(void) { unplug_for(20000); }

// However workspaces and mirrors came to be out of step, spacesd's own mirrors leave with the display.
static void test_mismatch(void) {
  // Plugged in with only the pinned space, then two workspaces.
  world();
  unplug();
  while (v_nsp > 1) v_remove(1);
  v_nwin = g_nnames = 0;
  v_show(sid_of("P"));
  v_ndisp = 2;
  v_insert(2, "y", true);
  on_display_reconfig(2, 0, NULL);
  run_ms(10000);
  run(2, "create", "one");
  run(2, "create", "two");
  settle();
  int mirrors, workspaces = count_workspaces(g_sp, g_nsp, &mirrors);
  assert(workspaces == 2 && mirrors == 2);
  unplug();
  assert(v_nsp == 3 && v_named("y") < 0);

  // A workspace added in Mission Control has no mirror; the next one made with alt+n is recorded all the same.
  world();
  v_insert(1, "X", false);
  settle();
  run(2, "create", "notes");
  settle();
  assert(v_nsp == 10);
  unplug();
  assert(v_nsp == 6 && v_named("X") >= 0);

  // yabai makes the mirror after alt+n gave up on it.
  world();
  snprintf(v_hang_on, sizeof(v_hang_on), "--create 2");
  run(2, "create", "notes");
  run_ms(5000);
  yabai_wakes();
  run(2, "create", "more");
  settle();
  assert(count_workspaces(g_sp, g_nsp, &mirrors) == 5 && mirrors == 5);
  unplug();
  assert(v_nsp == 6);

  // alt+w while the mirrors are being made.
  world();
  unplug();
  v_ndisp = 2;
  v_insert(2, "y", true);
  on_display_reconfig(2, 0, NULL);
  run_ms(1600);
  run(1, "destroy", NULL);
  run_ms(20000);
  settle();
  assert(count_workspaces(g_sp, g_nsp, &mirrors) == 2 && mirrors == 2);

  // A leftover mirror still holds a window when the display is back, and yabai sees the display late.
  world();
  add_win(3, "c");
  v_stuck_wid = 3;
  unplug();
  expect("stuck leftover", order(), "P A B C c");
  v_stuck_wid = 0;
  v_ndisp = 2;
  v_insert(2, "y", true);
  v_silent = true;
  on_display_reconfig(2, 0, NULL);
  run_ms(8000);
  yabai_wakes();
  run_ms(20000);
  settle();
  assert(count_workspaces(g_sp, g_nsp, &mirrors) == 3 && mirrors == 3 && v_named("c") < 0 && strcmp(space_of(3), "C") == 0);

  // A mirror the user drags to display 1 is theirs from then on.
  world();
  v_sp[v_named("c")].display = 1;
  v_move(v_named("c"), 4);
  add_win(3, "c");
  settle();
  on_display_reconfig(2, 0, NULL);
  run_ms(20000);
  unplug();
  expect("dragged mirror", space_of(3), "c");

  // The list is unclear just when an orphan is looked at; it still goes later.
  world();
  v_nwin = 1;
  v_remove(v_named("B"));
  schedule_sync();
  run_ms(1990);
  v_untyped_sid = sid_of("C");
  run_ms(20);
  v_untyped_sid = 0;
  settle();
  expect("unclear for a moment", order(), "P A C | a c");
  assert(v_dock_crashes == 0);
  printf("ok    world: mirrors made while the counts differ leave with the display, and only those\n");
}

static void plug_in(uint64_t ms) {
  v_ndisp = 2;
  v_insert(2, "blank", true);
  on_display_reconfig(2, 0, NULL);
  run_ms(ms);
}
// macOS drops the space a display came with and keeps the ones made there.
static void unplug_blank(void) {
  int i = v_named("blank");
  if (i >= 0) v_remove(i);
  unplug();
}
static void expect_mirrored(const char* what, int n) {
  char want[48];
  snprintf(want, sizeof(want), "%d workspaces with %d mirrors", n, n);
  int mirrors, workspaces = count_workspaces(g_sp, g_nsp, &mirrors);
  if (workspaces != n || mirrors != n) expect(what, order(), want);
}

enum lock { DIR_READ_ONLY, FILE_LOCKED, FILE_UNREADABLE };
static void lock_record(enum lock how, bool on) {
  if (how == DIR_READ_ONLY) assert(chmod(dir, on ? 0500 : 0700) == 0);
  if (how == FILE_LOCKED) assert(chflags(g_pairs_path, on ? UF_IMMUTABLE : 0) == 0);
  if (how == FILE_UNREADABLE) assert(chmod(g_pairs_path, on ? 0 : 0600) == 0);
}
static void lock_dir(void) { lock_record(DIR_READ_ONLY, true); }

// A mirror that is not on record stays behind as a workspace at the next unplug, and then gets a mirror of its own.
static void test_unsaved_record(void) {
  const struct { const char* what; enum lock how; const char* record; } CASES[] = {
    {"no file in a read-only directory", DIR_READ_ONLY, NULL},
    {"empty file in a read-only directory", DIR_READ_ONLY, ""},
    {"old pairs in a read-only directory", DIR_READ_ONLY, "a A\nb B\nc C\n"},
    {"locked empty file", FILE_LOCKED, ""},
    {"unreadable file", FILE_UNREADABLE, "a A\nb B\nc C\n"},
  };
  for (size_t k = 0; k < sizeof(CASES) / sizeof(CASES[0]); k++) {
    const char *what = CASES[k].what, *record = CASES[k].record;
    world();
    unplug();
    unlink(g_pairs_path);
    if (record) {
      FILE* f = fopen(g_pairs_path, "w");
      assert(f && fputs(record, f) >= 0 && fclose(f) == 0);
    }
    lock_record(CASES[k].how, true);
    for (int round = 0; round < 3; round++) {
      uint64_t sids = v_next_sid;
      plug_in(60000);
      expect(what, order(), "P A B C | blank");
      assert(v_next_sid == sids + 1); // the display's own space; none was made and removed again
      unplug_blank();
      expect(what, order(), "P A B C");
    }
    lock_record(CASES[k].how, false);
    expect(what, saved(g_pairs_path), record ? record : "");
    plug_in(60000);
    expect_mirrored(what, 3);
    unplug_blank();
    expect(what, order(), "P A B C");
  }

  // Replacing the file needs only its directory, so a read-only file is no obstacle.
  world();
  unplug();
  assert(chmod(g_pairs_path, 0400) == 0);
  plug_in(60000);
  expect_mirrored("read-only file", 3);
  unplug_blank();
  expect("read-only file", order(), "P A B C");

  // Mirrors on record still leave a display that came back at once, and a user's space on display 2 is not carried off.
  world();
  lock_dir();
  for (int i = 0; i < v_nsp; i++) { v_sp[i].display = 1; v_sp[i].visible = i == 1; }
  v_insert(2, "mine", false);
  add_win(3, "mine");
  plug_in(60000);
  expect("leftovers", order(), "P A B C | mine blank");
  lock_record(DIR_READ_ONLY, false);

  // An unreadable record says of no space on display 2 that it is a mirror, so one with a window must not be pulled.
  world();
  lock_record(FILE_UNREADABLE, true);
  on_display_reconfig(2, 0, NULL);
  run_ms(60000);
  expect("mirrors in use", order(), "P A B C | a b c");
  lock_record(FILE_UNREADABLE, false);

  // The record stops being writable at any one moment of a connect.
  int unrecorded = 0, reads = 0;
  for (;; reads++) {
    world();
    unplug();
    after_reads(reads, lock_dir);
    plug_in(60000);
    bool hit = v_reads_left < 0;
    v_reads_left = -1;
    int made = v_nsp - 5;
    if (hit && v_destroys > 3) unrecorded++;
    unplug_blank();
    lock_record(DIR_READ_ONLY, false);
    if (made < 0 || v_dock_crashes) expect("locked part way", order(), "no space lost");
    expect("locked part way", order(), "P A B C");
    plug_in(60000);
    expect_mirrored("locked part way", 3);
    if (!hit) break;
  }
  assert(reads > 20 && unrecorded > 0);
  printf("ok    world: no mirror is made or kept while its record cannot be saved, and a reconnect after that makes them\n");
}

// The same for alt+n with the display already there: the workspace comes all the same, its mirror only on record.
static void test_unsaved_create(void) {
  const struct { const char* what; enum lock how; } CASES[] = {
    {"alt+n, read-only directory", DIR_READ_ONLY},
    {"alt+n, locked file", FILE_LOCKED},
    {"alt+n, unreadable file", FILE_UNREADABLE},
  };
  for (size_t k = 0; k < sizeof(CASES) / sizeof(CASES[0]); k++) {
    const char* what = CASES[k].what;
    world();
    lock_record(CASES[k].how, true);
    expect(what, run(2, "create", "one"), "ok: created one");
    expect(what, run(2, "create", "two"), "ok: created two");
    settle();
    expect(what, order(), "P A B C new-8 new-9 | a b c");
    expect(what, name_for_uuid("new-9"), "two");
    assert(v_destroys == 0);
    lock_record(CASES[k].how, false);
    expect(what, saved(g_pairs_path), "a A\nb B\nc C\n");
    unplug();
    expect(what, order(), "P A B C new-8 new-9");
    plug_in(60000);
    expect_mirrored(what, 5);
    run(2, "create", "three");
    settle();
    expect_mirrored(what, 6);
    unplug_blank();
    assert(v_nsp == 7);
  }

  // The display came while the file could not be saved, so no workspace has a mirror.
  world();
  unplug();
  unlink(g_pairs_path);
  lock_dir();
  plug_in(60000);
  run(2, "create", "one");
  settle();
  expect("alt+n without mirrors", order(), "P A B C new-9 | blank");
  unplug_blank();
  expect("alt+n without mirrors", order(), "P A B C new-9");
  lock_record(DIR_READ_ONLY, false);

  // The record stops being writable at any one moment of alt+n.
  int kept = 0, destroyed = 0, none = 0;
  for (int reads = 0;; reads++) {
    const char* what = "alt+n, locked part way";
    world();
    after_reads(reads, lock_dir);
    expect(what, run(2, "create", "one"), "ok: created one");
    bool hit = v_reads_left < 0;
    v_reads_left = -1;
    if (v_nsp == 9) kept++;
    else if (v_destroys == 1) destroyed++;
    else if (v_next_sid == 8) none++;
    settle();
    unplug();
    lock_record(DIR_READ_ONLY, false);
    expect(what, order(), "P A B C new-8");
    assert(v_dock_crashes == 0);
    plug_in(60000);
    expect_mirrored(what, 4);
    if (!hit) break;
  }
  assert(kept > 1 && destroyed > 0 && none > 0);

  // Of displays that have traded places, positions do not say whose the mirror is, but it is on record as one.
  world();
  for (int i = 1; i < 4; i++) v_sp[i].display = 2;
  for (int i = 4; i < 7; i++) v_sp[i].display = 1;
  while (v_sp[1].display == 2) v_move(1, 6);
  v_show(sid_of("a"));
  v_show(sid_of("A"));
  rebuild_spaces();
  assert(mirrors_swapped());
  run(2, "create", "one");
  expect("alt+n, displays swapped", order(), "P a b c new-8 | A B C new-9");
  expect("alt+n, displays swapped", saved(g_pairs_path), "a A\nb B\nc C\nnew-9 -\n");
  assert(mirrors_swapped());
  printf("ok    world: alt+n makes the workspace but no mirror while its record cannot be saved, and keeps none unrecorded\n");
}

static void test_spare(void) {
  char why[64];
  world();
  assert(spare_space(sid_of("c"), why, sizeof(why)) >= 0);
  expect("a name", (spare_space(sid_of("C"), why, sizeof(why)), why), "kept: it has a name");
  expect("a window", (spare_space(sid_of("b"), why, sizeof(why)), why), "kept: it holds windows");
  v_untyped_sid = sid_of("A");
  expect("no type", (spare_space(sid_of("c"), why, sizeof(why)), why), "kept: the space list is unclear");
  v_untyped_sid = 0;
  fault(F_NO_WINDOWS, "b", 0, 1);
  expect("windows missed once", (spare_space(sid_of("b"), why, sizeof(why)), why), "kept: it holds windows");

  // A visible space leaves the screen before it is carried to the other display.
  v_show(sid_of("b"));
  rebuild_spaces();
  assert(carry_space(sp_by_uuid("b"), 1, why, sizeof(why)));
  assert(v_dock_crashes == 0 && v_sp[v_named("b")].display == 1);
  printf("ok    world: a space with a name, a window or an unclear list is never spare\n");
}

static void expect_frame(const char* what, double x, double y, double w, double h) {
  char got[64], want[64];
  snprintf(got, sizeof(got), "%.0f,%.0f %.0fx%.0f", v_frame.origin.x, v_frame.origin.y, v_frame.size.width, v_frame.size.height);
  snprintf(want, sizeof(want), "%.0f,%.0f %.0fx%.0f", x, y, w, h);
  expect(what, got, want);
}

// Displays are 1500x900 here. A window alt+w takes off display 2 arrives a moment later, at its old size.
static void test_frames(void) {
  g_cfg.bar_height = 40;
  for (int fails = 0; fails < 3; fails++) {
    world();
    add_win(3, "a");
    v_frame = CGRectMake(1500, 40, 2000, 1400);
    run(1, "destroy", NULL);
    run_ms(100);
    expect_frame("not arrived yet", 1500, 40, 2000, 1400);
    v_frame = CGRectMake(200, 40, 2000, 1400);
    v_ax_fails = fails;
    run_ms(2000);
    expect_frame("fitted", 0, 40, 1500, 860);
    assert(v_frames_set == fails + 1);
  }
  for (int rejects = 0; rejects < 2; rejects++) {
    world();
    add_win(3, "a");
    run(1, "destroy", NULL);
    v_fixed_size = !rejects;
    v_rejects_size = rejects;
    v_frame = CGRectMake(1200, 40, 500, 400);
    run_ms(2000);
    expect_frame("moved, not resized", 1000, 40, 500, 400);
    assert(v_frames_set == 1);
  }

  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 500, 400);
  expect("maximize", run(1, "maximize", NULL), "ok: window 1 maximized");
  expect_frame("maximize", 0, 40, 1500, 860);
  expect("maximize again", run(1, "maximize", NULL), "ok: window 1 maximized");
  expect_frame("maximize again", 0, 40, 1500, 860);
  v_ax_fails = 1;
  expect("maximize, app hung", run(1, "maximize", NULL), "err: window 1 refused the frame");

  // The window server shows the new size late, and Terminal stops at a whole row.
  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 500, 400);
  v_lag_us = 200000;
  v_row_h = 14;
  expect("maximize by rows", run(1, "maximize", NULL), "ok: window 1 maximized");
  expect_frame("maximize by rows", 0, 40, 1500, 854);
  assert(v_frames_set == 1);

  // Calculator rejects the size with an error, so it is never moved.
  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 230, 408);
  v_rejects_size = true;
  expect("maximize, size rejected", run(1, "maximize", NULL), "err: window 1 refused the frame");
  expect_frame("maximize, size rejected", 300, 200, 230, 408);
  assert(v_frames_set == 0);

  // An app that accepts the size and keeps or caps its own gets its frame back.
  for (int caps = 0; caps < 2; caps++) {
    world();
    v_focused = 1;
    v_frame = CGRectMake(300, 200, 500, 400);
    v_fixed_size = !caps;
    v_max_h = caps ? 600 : 0;
    v_lag_us = 60000;
    uint64_t before = v_us;
    expect("maximize, size clamped", run(1, "maximize", NULL), "err: window 1 refused the frame");
    expect_frame("maximize, size clamped", 300, 200, 500, 400);
    assert(v_frames_set == 2 && v_us - before < 600000);
  }

  for (int rejects = 0; rejects < 2; rejects++) {
    world();
    v_focused = 1;
    v_frame = CGRectMake(300, 200, 500, 400);
    v_fixed_size = !rejects;
    v_rejects_size = rejects;
    expect("theater, fixed size", run(1, "theater", NULL), "ok: theater on mc=2 wid=1");
    run_ms(1000);
    expect_frame("theater, fixed size", 500, 270, 500, 400);
    expect("theater off, fixed size", run(1, "theater", NULL), "ok: theater off mc=2");
    expect_frame("theater off, fixed size", 300, 200, 500, 400);
  }

  // Theater works on the space without a UUID, and says so when the window keeps its size.
  world();
  v_sp[v_named("A")].uuid[0] = '\0';
  settle();
  v_focused = 1;
  v_ax_fails = 1;
  assert(strstr(run(1, "theater", NULL), "ok: theater on") && strstr(v_reply, "refused the size"));
  assert(g_ntheater == 1);
  expect("theater", run(1, "theater", NULL), "ok: theater off mc=2");
  g_cfg.bar_height = 0;
  printf("ok    world: windows are fitted, maximized and put in Theater mode, and a refusal is retried or reported\n");
}

// alt+h, alt+l and alt+c, and what they share with alt+f.
static void test_snaps(void) {
  const struct { const char *cmd, *arg, *ok; } CMDS[] = {
    {"maximize", NULL, "ok: window 1 maximized"},
    {"snap", "left", "ok: window 1 snapped left"},
    {"snap", "right", "ok: window 1 snapped right"},
    {"center", NULL, "ok: window 1 centered"},
  };
  // Display 1 is 1500x900 at 0,0 and display 2, of an odd width, 2001x1100 at -2001,-100.
  const double WANT[2][4][4] = {
    {{0, 40, 1500, 860}, {0, 40, 750, 860}, {750, 40, 750, 860}, {500, 270, 500, 400}},
    {{-2001, -60, 2001, 1060}, {-2001, -60, 1000, 1060}, {-1001, -60, 1001, 1060}, {-1251, 270, 500, 400}},
  };
  g_cfg.bar_height = 40;
  for (int c = 0; c < 4; c++) {
    const char* what = CMDS[c].arg ? CMDS[c].arg : CMDS[c].cmd;
    bool moves_only = c == 3;
    for (int d = 0; d < 2; d++) {
      world();
      v_focused = 1;
      if (d) v_win[0].sid = sid_of("a");
      v_frame = d ? CGRectMake(-1900, 100, 500, 400) : CGRectMake(300, 200, 500, 400);
      v_lag_us = 60000;
      const double* w = WANT[d][c];
      for (int again = 0; again < 2; again++) {
        expect(what, run(CMDS[c].arg ? 2 : 1, CMDS[c].cmd, CMDS[c].arg), CMDS[c].ok);
        expect_frame(what, w[0], w[1], w[2], w[3]);
      }
      assert(v_frames_set == (moves_only ? 0 : 2));

      // yabai loses the focus after a Space switch while a sticky window has it, and may name a hidden space for it.
      world();
      v_ax_focused = 1;
      v_yabai_no_focused = true;
      v_win[0].sticky = true;
      v_win[0].sid = sid_of(d ? "c" : "C");
      v_frame = d ? CGRectMake(-1900, 100, 500, 400) : CGRectMake(300, 200, 500, 400);
      expect(what, run(CMDS[c].arg ? 2 : 1, CMDS[c].cmd, CMDS[c].arg), CMDS[c].ok);
      expect_frame(what, w[0], w[1], w[2], w[3]);
    }

    const char* const REFUSALS[] = {
      "err: window is tiled", "err: window is in native fullscreen", "err: no focused window", "err: no focused window",
      "err: yabai is not answering", "err: window 1 refused the frame",
      "err: window 1: no Accessibility permission, run spacesd -m axprompt",
    };
    for (int r = 0; r < 7; r++) {
      world();
      v_focused = 1;
      v_frame = CGRectMake(300, 200, 500, 400);
      if (r == 0) v_win[0].tiled = true;
      if (r == 1) v_win[0].fullscreen = true;
      if (r == 2) v_focused = 0;
      if (r == 3) v_focused = 0, v_ax_focused = 1, v_win[0].sid = sid_of("B"); // the front app's window, on a hidden space
      if (r == 4) v_silent = true;
      if (r == 5) v_ax_fails = 1;
      if (r == 6) v_ax_untrusted = true;
      expect(what, run(CMDS[c].arg ? 2 : 1, CMDS[c].cmd, CMDS[c].arg), REFUSALS[r]);
      expect_frame(what, 300, 200, 500, 400);
    }

    // A fixed or limited size: centred all the same, otherwise refused and put back.
    for (int limit = 0; limit < 4; limit++) {
      world();
      v_focused = 1;
      v_frame = CGRectMake(300, 200, 500, 400);
      v_fixed_size = limit == 0;
      v_rejects_size = limit == 1;
      v_max_h = limit == 2 ? 600 : 0;
      v_min_w = limit == 3 ? 800 : 0;
      bool fits = moves_only || (limit == 3 && c == 0);
      if (limit == 3) v_frame.size.width = 800;
      expect(what, run(CMDS[c].arg ? 2 : 1, CMDS[c].cmd, CMDS[c].arg), fits ? CMDS[c].ok : "err: window 1 refused the frame");
      if (!fits) expect_frame(what, 300, 200, limit == 3 ? 800 : 500, 400);
      else if (moves_only) expect_frame(what, limit == 3 ? 350 : 500, 270, limit == 3 ? 800 : 500, 400);
      else expect_frame(what, 0, 40, 1500, 860);
    }
  }

  // Larger than the display: from its top left corner, at its own size.
  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 1800, 1000);
  expect("center, too large", run(1, "center", NULL), "ok: window 1 centered");
  expect_frame("center, too large", 0, 40, 1800, 1000);

  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 500, 400);
  expect("snap without a side", run(1, "snap", NULL), "err: snap left|right");
  expect("snap to an unknown side", run(2, "snap", "top"), "err: snap left|right");
  expect_frame("snap without a side", 300, 200, 500, 400);
  g_cfg.bar_height = 0;
  printf("ok    world: a window is snapped to a half, maximized and centred on its own display, or stays as it was\n");
}

static void test_fullscreen(void) {
  const char* const ENTERS = "ok: window 1 enters fullscreen";
  const char* const LEAVES = "ok: window 1 leaves fullscreen";
  // Who names the focused window: yabai, Accessibility, or Accessibility for one yabai has no record of.
  for (int d = 0; d < 2; d++) {
    for (int by = 0; by < 3; by++) {
      world();
      if (d) v_win[0].sid = sid_of("a");
      v_frame = CGRectMake(300, 200, 500, 400);
      v_focused = by == 0 ? 1 : 0;
      v_ax_focused = by == 0 ? 0 : 1;
      v_unknown_wid = by == 2 ? 1 : 0;
      for (int round = 0; round < 2; round++) {
        uint64_t before = v_us;
        expect("fullscreen on", run(1, "fullscreen", NULL), ENTERS);
        expect("fullscreen on", order(), d ? "P A B C | a F b c" : "P A F B C | a b c");
        expect("fullscreen on", space_of(1), "F");
        expect("maximize in fullscreen", run(1, "maximize", NULL), "err: window is in native fullscreen");
        expect("pin in fullscreen", run(1, "pin", NULL), "err: window is in native fullscreen");
        expect("fullscreen off", run(1, "fullscreen", NULL), LEAVES);
        expect("fullscreen off", order(), "P A B C | a b c");
        expect("fullscreen off", space_of(1), d ? "a" : "A");
        expect_frame("fullscreen off", 300, 200, 500, 400);
        assert(v_us == before); // never waits for the animation
        settle();
      }
    }
  }

  const char* const REFUSALS[] = {
    "err: no focused window", "err: no focused window", "err: yabai is not answering",
    "err: window 1 has no native fullscreen", "err: window 1 did not answer", "err: window 1 did not accept the change",
    "err: window 1: no Accessibility permission, run spacesd -m axprompt",
  };
  for (int theater = 0; theater < 2; theater++) {
    for (int r = 0; r < 7; r++) {
      world();
      v_focused = 1;
      v_frame = CGRectMake(300, 200, 500, 400);
      if (theater) assert(strncmp(run(1, "theater", NULL), "ok: theater on", 14) == 0);
      if (r == 0) v_focused = 0;
      if (r == 1) v_focused = 2; // on b, which is not on screen
      if (r == 2) v_silent = true;
      if (r == 3) v_no_fullscreen = true;
      if (r == 4) v_ax_mute = true;
      if (r == 5) v_refuses_fullscreen = true;
      if (r == 6) v_ax_untrusted = true;
      // Theater mode has to end before the app is asked, so only that refusal leaves it off.
      bool ended = theater && r == 5;
      expect("fullscreen refused", run(1, "fullscreen", NULL),
             ended ? "err: window 1 did not accept the change, Theater mode is off" : REFUSALS[r]);
      expect("fullscreen refused", order(), "P A B C | a b c");
      assert(g_ntheater == (theater && !ended));
      if (!theater || ended) expect_frame("fullscreen refused", 300, 200, 500, 400);
    }
  }

  // Theater mode ends when its window goes fullscreen, and the frame from before it comes back.
  world();
  v_focused = 1;
  v_frame = CGRectMake(300, 200, 500, 400);
  expect("theater", run(1, "theater", NULL), "ok: theater on mc=2 wid=1");
  assert(v_frame.size.width == 1500);
  expect("theater to fullscreen", run(1, "fullscreen", NULL), ENTERS);
  assert(g_ntheater == 0);
  run_ms(2000); // the settle passes leave the window alone
  expect("theater in fullscreen", run(1, "theater", NULL), "err: the space is in native fullscreen");
  assert(g_ntheater == 0);
  expect("fullscreen off after theater", run(1, "fullscreen", NULL), LEAVES);
  expect_frame("fullscreen off after theater", 300, 200, 500, 400);

  // Another window's Theater mode stays.
  world();
  add_win(3, "A");
  v_focused = 1;
  run(1, "theater", NULL);
  v_focused = 3;
  expect("fullscreen beside theater", run(1, "fullscreen", NULL), "ok: window 3 enters fullscreen");
  assert(g_ntheater == 1 && g_theater[0].wid == 1);
  expect("fullscreen beside theater", run(1, "fullscreen", NULL), "ok: window 3 leaves fullscreen");
  expect("theater off", run(1, "theater", NULL), "ok: theater off mc=2");

  // A pinned window stays pinned; one that got into fullscreen some other way can leave.
  world();
  v_focused = 1;
  expect("pin", run(1, "pin", NULL), "ok: window 1 pinned");
  expect("fullscreen when pinned", run(1, "fullscreen", NULL), "err: window 1 is pinned, unpin it first");
  assert(v_win[0].above && v_win[0].sticky && g_npinned == 1 && v_pin_borders_live == 1);
  expect("fullscreen when pinned", order(), "P A B C | a b c");
  assert(sls_window_ax_set_fullscreen(100, 1, true));
  expect("pinned leaves fullscreen", run(1, "fullscreen", NULL), LEAVES);
  assert(v_win[0].above && v_win[0].sticky && g_npinned == 1 && v_pin_borders_live == 1);
  expect("unpin", run(1, "pin", NULL), "ok: window 1 unpinned");

  printf("ok    world: a window enters and leaves native fullscreen, unless pinned or unable, and Theater mode ends first\n");
}

static void test_names(void) {
  world();
  char tmp[600];
  snprintf(tmp, sizeof(tmp), "%s.tmp", g_names_path);
  assert(mkdir(tmp, 0700) == 0); // the save cannot open its temporary file
  expect("rename", run(2, "rename", "code"), "ok: 1=code (not saved yet, trying again; see the log)");
  names_retry_save();
  expect("names", saved(g_names_path), "C=mail\n");
  assert(rmdir(tmp) == 0);
  names_retry_save();
  expect("names", saved(g_names_path), "C=mail\nA=code\n");
  expect("rename", run(2, "rename", "web"), "ok: 1=web");

  // A names file that is there but unreadable is not replaced by what spacesd knows without it.
  assert(chmod(g_names_path, 0) == 0);
  g_nnames = 0;
  names_load_or_migrate();
  assert(strstr(run(2, "rename", "lost"), "not saved yet"));
  assert(chmod(g_names_path, 0600) == 0);
  expect("names", saved(g_names_path), "C=mail\nA=web\n");
  names_retry_save();
  expect("names read later", saved(g_names_path), "A=lost\nC=mail\n");

  // A leftover mirror the user has named stays, though spacesd restarts and cannot read the name.
  world();
  add_win(3, "c");
  v_stuck_wid = 3;
  unplug();
  v_nwin--;
  v_show(v_active = sid_of("c"));
  settle();
  assert(strncmp(run(2, "rename", "music"), "ok", 2) == 0);
  assert(chmod(g_names_path, 0) == 0);
  g_nnames = 0;
  names_load_or_migrate();
  v_ndisp = 2;
  v_insert(2, "blank", true);
  on_display_reconfig(2, 0, NULL);
  run_ms(60000);
  assert(v_named("c") >= 0 && !strstr(saved(g_pairs_path), "c C"));
  assert(chmod(g_names_path, 0600) == 0);
  names_retry_save();

  // Nor do mirrors pile up while it cannot be read.
  world();
  assert(chmod(g_names_path, 0) == 0);
  names_load_or_migrate();
  for (int round = 0; round < 3; round++) {
    if (round) v_remove(v_named("blank")); // macOS drops the space a display came with, if it is empty
    unplug();
    v_ndisp = 2;
    v_insert(2, "blank", true);
    on_display_reconfig(2, 0, NULL);
    run_ms(60000);
    int mirrors;
    assert(count_workspaces(g_sp, g_nsp, &mirrors) == 3 && mirrors == 3);
  }
  assert(chmod(g_names_path, 0600) == 0);
  names_retry_save();

  // With a full table, the name goes to the space the user is on, though another one leaves meanwhile.
  for (int calls = 0; calls < 8; calls++) {
    world();
    for (int i = 0; g_nnames < MAX_NAMES; i++) snprintf(g_names[g_nnames].uuid, 40, "gone%d", i), snprintf(g_names[g_nnames++].name, 64, "old");
    v_show(v_active = sid_of("B"));
    after_reads(calls, a_leaves);
    run(2, "rename", "mine");
    v_reads_left = -1;
    expect("C keeps its name", name_for_uuid("C"), "mail");
    if (strncmp(v_reply, "ok", 2) == 0) expect("B is named", name_for_uuid("B"), "mine");
  }

  // One list without C, whose name is the oldest, does not cost C that name.
  for (int after = 0; after < 10; after++) {
    world();
    for (int i = 0; g_nnames < MAX_NAMES; i++) snprintf(g_names[g_nnames].uuid, 40, "gone%d", i), snprintf(g_names[g_nnames++].name, 64, "old");
    fault(F_MISSING, "C", after, 1);
    run(2, "rename", "mine");
    expect("C keeps its name", name_for_uuid("C"), "mail");
  }
  printf("ok    world: a name that could not be saved is reported and saved later\n");
}

// Everything a command can change, once things are quiet.
static const char* outcome(void) {
  static char out[2048];
  settle();
  size_t off = 0;
  buf_appendf(out, sizeof(out), &off, "%s\n%s", order(), saved(g_pairs_path));
  buf_appendf(out, sizeof(out), &off, "%s1 on %s, 2 on %s\n", saved(g_names_path), space_of(1), space_of(2));
  return out;
}

// One wrong answer during a command leaves what the command does on a good day, or an error and nothing changed.
static void test_wrong_target(void) {
  const char* all[] = {"P", "A", "B", "C", "a", "b", "c"};
  const enum fault_kind kinds[] = {F_MISSING, F_WRONG_TYPE, F_WRONG_DISPLAY, F_ACTIVE, F_CURRENT};
  const char* commands[][2] = {{"destroy", ""}, {"move", "right"}, {"move", "left"}, {"rename", "x"}};
  char want[2048], untouched[2048];
  world();
  snprintf(untouched, sizeof(untouched), "%s", outcome());
  for (int c = 0; c < 4; c++) {
    for (int focus = 1; focus < 7; focus++) {
      for (int f = -1; f < 5 * 7 * 6; f++) {
        world();
        v_show(v_active = sid_of(all[focus]));
        settle();
        if (f >= 0) fault(kinds[f % 5], all[f / 5 % 7], f / 35, 1);
        run(c ? 2 : 1, commands[c][0], commands[c][1]);
        const char* got = outcome();
        if (f < 0) snprintf(want, sizeof(want), "%s", got);
        else if (strncmp(v_reply, "ok", 2) != 0 && strcmp(got, untouched) == 0) continue;
        if (strcmp(got, want) != 0) printf("%s on %s, %s %s after %d: %s\n", commands[c][0], all[focus], FAULTS[kinds[f % 5]], all[f / 5 % 7], f / 35, v_reply);
        expect("wrong answer during a command", got, want);
      }
    }
  }

  // A list that lacks display 2 once does not count as an unplug.
  for (int after = 0; after < 6; after++) {
    world();
    on_display_reconfig(2, 0, NULL);
    fault(F_ONE_DISPLAY, "A", after, 1);
    run_ms(20000);
    expect("one display for a moment", outcome(), untouched);
    unplug();
    expect("a real unplug later", order(), "P A B C");
  }

  // A mirror listed on display 1 once, while a connect looks for leftovers, is not one.
  for (int f = 0; f < 3 * 12; f++) {
    world();
    on_display_reconfig(2, 0, NULL);
    fault(F_WRONG_DISPLAY, all[4 + f % 3], f / 3, 1);
    run_ms(20000);
    expect("mirror on display 1 for a moment", outcome(), untouched);
    assert(v_destroys == 0);
  }

  // Closing a workspace whose mirror is not on record, or not where it is expected, leaves what is there.
  world();
  v_swapped = true;
  v_show(v_active = sid_of("b"));
  assert(strncmp(run(1, "destroy", NULL), "refused", 7) == 0);
  assert(v_destroys == 0);
  world();
  v_nwin = 0;
  v_insert(1, "X", false);
  v_move(v_named("X"), 2);
  v_show(v_active = sid_of("X"));
  settle();
  expect("alt+w without a mirror", run(1, "destroy", NULL), "ok");
  expect("alt+w without a mirror", outcome(), "P A B C | a b c\na A\nb B\nc C\nC=mail\n1 on , 2 on \n");

  // One workspace and its mirror trade places: the commands still work, and what shares a rank is a pair from then on.
  world();
  v_sp[v_named("a")].display = 1;
  v_move(v_named("a"), 4);
  struct vspace s = v_sp[v_named("A")];
  v_remove(v_named("A"));
  v_sp[v_at(v_insert(2, "A", false))].sid = s.sid;
  v_show(v_active = sid_of("B"));
  settle();
  on_display_reconfig(2, 0, NULL);
  run_ms(20000);
  expect("traded places", run(2, "rename", "x"), "ok: 1=x");
  expect("traded places", outcome(), "P B C a | b c A\nb B\nc C\nA a\nC=mail\nB=x\n1 on A, 2 on b\n");

  // A new workspace gets its mirror, whatever one list lacks.
  for (int f = 0; f < 7 * 40; f++) {
    world();
    fault(F_MISSING, all[f % 7], f / 7, 1);
    expect("create", run(2, "create", "x"), "ok: created x");
    settle();
    v_fault.kind = F_NONE;
    rebuild_spaces();
    int mirrors;
    assert(count_workspaces(g_sp, g_nsp, &mirrors) == 4 && mirrors == 4);
  }
  printf("ok    world: one wrong answer never sends a command to another space\n");
}

// ---- The rule: spacesd removes, records and names only the right space, whatever one macOS call says ----
static char p_trace[16384], p_pairs[8192];
static size_t p_off;
static unsigned p_seed, p_rand;
static uint64_t p_closing;        // what alt+w was pressed on
static char p_name[MAX_SIDS][16]; // by sid: the name the user gave

static unsigned rnd(unsigned n) {
  p_rand ^= p_rand << 13;
  p_rand ^= p_rand >> 17;
  p_rand ^= p_rand << 5;
  return p_rand % n;
}
static void trace(const char* fmt, ...) {
  char line[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  buf_appendf(p_trace, sizeof(p_trace), &p_off, "  %s\n", line);
  fprintf(stderr, "---- %s\n", line);
}
static void violated(const char* what, const char* uuid) {
  printf("FAIL  world: %s: %s\n%s  now: %s\n  on record:\n%s",
         what, *uuid ? uuid : "()", p_trace, order(), saved(g_pairs_path));
  exit(1);
}

// Two displays with a fullscreen space F after A, or after a, and windows 7 to 9 on c, C and F.
static void world_with_fullscreen(const char* after) {
  world();
  int i = v_named(after);
  v_sp[v_at(v_insert(v_sp[i].display, "F", false))].type = 4;
  v_move(v_named("F"), v_named(after) + 1);
  add_win(7, "c");
  add_win(8, "C");
  add_win(9, "F");
  sync_now();
}

// One wrong answer during a send leaves the window where a good day would put it, or where it was.
static void test_send(void) {
  const char* all[] = {"P", "A", "F", "B", "C", "a", "b", "c"};
  const enum fault_kind kinds[] = {F_MISSING, F_UNTYPED, F_WRONG_TYPE, F_WRONG_DISPLAY, F_ONE_DISPLAY};
  // Window 1 is on A and window 2 on b.
  const struct { uint32_t wid; const char *target, *want; } sends[] = {
    {1, "w1", "a"}, {1, "w2", "B"}, {1, "w3", "C"}, {1, "1", "P"}, {2, "w1", "A"}, {2, "w2", "B"}, {2, "w3", "C"}, {2, "1", "P"},
  };
  for (int s = 0; s < 8; s++) {
    for (int f = -1; f < 5 * 8 * 6 * 2; f++) {
      world_with_fullscreen("A");
      v_focused = sends[s].wid;
      char start[40];
      snprintf(start, sizeof(start), "%s", space_of(v_focused));
      if (f >= 0) fault(kinds[f % 5], all[f / 5 % 8], f / 40 % 6, f < 240);
      run(2, "send", sends[s].target);
      v_fault.kind = F_NONE;
      if (f >= 0 && strncmp(v_reply, "err", 3) == 0 && strcmp(space_of(v_focused), start) == 0) continue;
      if (strcmp(space_of(v_focused), sends[s].want) != 0 && f >= 0)
        printf("send %s from %s, %s %s after %d: %s\n", sends[s].target, start, FAULTS[kinds[f % 5]], all[f / 5 % 8], f / 40 % 6, v_reply);
      expect("wrong answer during a send", space_of(v_focused), sends[s].want);
    }
  }
  printf("ok    world: a window is sent to the space asked for, or not at all\n");
}

static void expect_windows(const char* what, const char* const want[5]) {
  const uint32_t wids[] = {1, 2, 7, 8, 9};
  for (int w = 0; w < 5; w++) expect(what, space_of(wids[w]), want[w]);
}

// Where windows were at the last sync is what an unplug or a reconfiguration later puts them back to.
static void test_window_snapshot(void) {
  const char* all[] = {"P", "A", "B", "C", "a", "F", "b", "c"};
  const enum fault_kind kinds[] = {F_NONE, F_MISSING, F_UNTYPED, F_WRONG_TYPE, F_WRONG_DISPLAY, F_NO_WINDOWS};
  for (int f = 0; f < 2 * 6 * 8 * 6; f++) {
    world_with_fullscreen("a");
    fault(kinds[f / 2 % 6], all[f / 12 % 8], f / 96, 1);
    schedule_sync();
    run_ms(10);
    v_fault.kind = F_NONE;
    if (f % 2) unplug();
    else { on_display_reconfig(2, 0, NULL); run_ms(20000); }
    const char* const together[] = {"A", "b", "c", "C", "F"}; // windows 1, 2, 7, 8 and 9
    const char* const alone[] = {"A", "B", "C", "C", "F"};
    expect_windows(f % 2 ? "unplug" : "reconfigure", f % 2 ? alone : together);
  }

  // A program moves window 2 to another workspace, which sends no event; the next sweep sees it.
  for (int how = 0; how < 2; how++) {
    world();
    for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("C");
    five_second_sweep();
    if (how) unplug();
    else { on_display_reconfig(2, 0, NULL); run_ms(20000); }
    expect("moved without an event", space_of(2), "C");
  }

  // macOS drops a mirror and its window during a reconfiguration: the window goes to the workspace.
  world();
  on_display_reconfig(2, 0, NULL);
  for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("a");
  schedule_sync(); // this one must not take that for the user's doing
  run_ms(20000);
  expect("thrown off its mirror", space_of(2), "b");

  // A window sent, or moved after the unplug, while the display change still settles is left there.
  world();
  v_focused = 2;
  on_display_reconfig(2, 0, NULL);
  assert(strncmp(run(2, "send", "w3"), "ok", 2) == 0);
  run_ms(20000);
  expect("sent during a display change", space_of(2), "C");
  world();
  v_focused = 2;
  snprintf(v_hang_on, sizeof(v_hang_on), "window");
  on_display_reconfig(2, 0, NULL);
  assert(strncmp(run(2, "send", "w3"), "err", 3) == 0);
  yabai_wakes();
  run_ms(20000);
  expect("sent late during a display change", space_of(2), "C");

  // A mirror that cannot be removed at once gives the disconnect a second pass. It brings back a window that is still
  // on space 1, where macOS put it, and leaves one the user has moved since.
  for (int moved = 0; moved < 2; moved++) {
    world();
    v_stuck_wid = 2;
    v_remove(v_named("b"));
    for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("P");
    unplug_for(2000);
    v_stuck_wid = 0;
    if (moved) for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("C");
    run_ms(20000);
    expect("second pass", space_of(2), moved ? "C" : "B");
    // Later ones have no say in where the user puts it.
    for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("A");
    for (int n = 0; n < 3; n++) { run(2, "mirror", "disconnect"); run_ms(5000); }
    expect("moved after an unplug", space_of(2), "A");
  }

  // Nor does the second pass undo what the user undid of the first.
  world();
  v_remove(v_named("b"));
  for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("P");
  unplug_for(2000);
  expect("first pass", space_of(2), "B");
  for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("P");
  run_ms(20000);
  expect("put back by the user", space_of(2), "P");

  // One wrong answer when the display change is decided, or no list at all just after a drag, moves no window.
  for (int after = 0; after < 10; after++) {
    world();
    on_display_reconfig(2, 0, NULL);
    run_ms(1400);
    fault(F_WRONG_DISPLAY, "b", after, 1);
    run_ms(20000);
    expect("wrong display while deciding", space_of(2), "b");
  }
  const enum fault_kind no_display[] = {F_NO_LIST, F_ONE_DISPLAY};
  for (int k = 0; k < 2; k++) {
    world();
    for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == 2) v_win[w].sid = sid_of("C");
    fault(no_display[k], "b", 0, 1);
    schedule_sync();
    run_ms(10);
    unplug();
    expect(k ? "one display after a drag" : "no list after a drag", space_of(2), "C");
  }

  // A sweep that finds the list unclear leaves the last good one for alt+N, which does not read it again.
  world();
  fault(F_UNTYPED, "B", 0, 10);
  five_second_sweep();
  assert(spaces_sound(g_sp, g_nsp));

  // A workspace the user keeps on display 2 is no mirror, so its window stays with it.
  world();
  v_insert(2, "X", false);
  add_win(3, "X");
  settle();
  unplug();
  expect("a workspace on display 2", space_of(3), "X");
  printf("ok    world: a display change brings windows back only to their own workspace\n");
}

static void put_win(uint32_t wid, const char* on) {
  for (int w = 0; w < v_nwin; w++) if (v_win[w].wid == wid) v_win[w].sid = sid_of(on);
}
// macOS drops mirror b with the display and puts its window on the pinned space.
static void unplug_dropping_b(void) {
  v_remove(v_named("b"));
  put_win(2, "P");
  unplug();
}

// A window scan that fails says nothing about where windows are; one that finds none on display 2 does.
static void test_failed_scan(void) {
  const enum fault_kind kinds[] = {F_NO_WINDOWS, F_NO_QUERY, F_NO_ITERATOR};
  for (int k = 0; k < 3; k++) {
    for (int sweeps = 1; sweeps <= 3; sweeps++) {
      world();
      v_faults_hit = 0;
      fault(kinds[k], "b", 0, 1000);
      for (int n = 0; n < sweeps; n++) five_second_sweep();
      assert(v_faults_hit == 2 * sweeps && win_on_sid(sid_of("b")) == 1 && win_on_sid(sid_of("A")) == 1);
      v_fault.kind = F_NONE;
      unplug_dropping_b();
      expect("failed scan before an unplug", space_of(2), "B");
      expect("failed scan before an unplug", order(), "P A B C");
    }

    // The user moves the window to space 1, and the next good scan sees display 2 without windows.
    world();
    put_win(2, "P");
    fault(kinds[k], "A", 0, 2);
    five_second_sweep();
    assert(v_fault.kind == F_NONE);
    five_second_sweep();
    unplug_dropping_b();
    expect("no windows on display 2", space_of(2), "P");

    // Failures while the unplug itself is handled. If mirror b outlives its window's move, no second pass follows.
    for (int after = 0; after < 16; after++) {
      for (int reads = 1; reads <= 4; reads++) {
        world();
        fault(kinds[k], "A", after, reads);
        if (reads % 2) { put_win(2, "P"); unplug(); }
        else unplug_dropping_b();
        expect("failed scan during an unplug", space_of(2), "B");
        expect("failed scan during an unplug", order(), "P A B C");
      }
    }
  }

  // The last good answer predates the pin, so it must not pass for an unpin.
  world();
  v_focused = 1;
  expect("pin", run(1, "pin", NULL), "ok: window 1 pinned");
  fault(F_NO_WINDOWS, "A", 0, 2);
  five_second_sweep();
  assert(g_npinned == 1 && v_pin_borders_live == 1);
  run(1, "pin", NULL);

  // While scans keep failing, no space passes for empty.
  char why[64];
  world();
  fault(F_NO_WINDOWS, "b", 0, 1000);
  expect("no scan", (spare_space(sid_of("c"), why, sizeof(why)), why), "kept: the window list is unclear");
  printf("ok    world: a failed window scan keeps the last good snapshot, and an empty one clears it\n");
}

// alt+w moves window 3 off mirror a, which outlives A if a list lacks display 2 just then. A display change that begins
// before or after that must not put the window back on it.
static void test_close_and_reconfigure(void) {
  for (int before = 0; before < 2; before++) {
    int after = 0, survived = 0;
    for (;; after++) {
      world();
      add_win(3, "a");
      settle();
      if (before) on_display_reconfig(2, 0, NULL);
      fault(F_ONE_DISPLAY, "a", after, 0);
      run(1, "destroy", NULL);
      bool hit = v_fault.until > 0;
      v_fault.kind = F_NONE;
      bool closed = v_named("A") < 0;
      expect("alt+w", space_of(3), closed ? "B" : "a");
      if (closed && v_named("a") >= 0) survived++;
      if (!before) on_display_reconfig(2, 0, NULL);
      run_ms(20000);
      expect("closed around a display change", space_of(3), closed ? "B" : "a");
      if (!hit) break;
    }
    assert(after > 10 && survived > 0);
  }
  printf("ok    world: a display change leaves the windows of a closed workspace where alt+w put them\n");
}

static int v_gone_by_replug, v_window_lists_by_replug;
static void display_is_back(void) {
  v_ndisp = 2;
  const char* mirrors[] = {"a", "b", "c"};
  for (int k = 0; k < 3; k++) {
    int i = v_named(mirrors[k]);
    if (i < 0) continue;
    struct vspace s = v_sp[i];
    v_remove(i);
    v_sp[v_at(v_insert(2, s.uuid, false))].sid = s.sid;
  }
  v_insert(2, "blank", true);
  v_gone_by_replug = v_destroys;
  v_window_lists_by_replug = v_window_lists;
  on_display_reconfig(2, 0, NULL);
}
// Every check that a mirror is spare lists windows, and leaving the screen does not.
static void judge_replug(int i) {
  if (v_sp[i].display == 2 && v_window_lists != v_window_lists_by_replug)
    expect("removed after a check that saw the display back", v_sp[i].uuid, "");
}

// Plugged in again while its mirrors are being removed, by the first pass or by the delayed second one: the one that is
// already leaving the screen may go, the others stay.
static void test_replug_midway(void) {
  for (int retry = 0; retry < 2; retry++) {
    int after = 1;
    for (;; after++) {
      world();
      add_win(3, "a");
      add_win(4, "c");
      if (retry) v_stuck_wid = EVERY_WID;
      unplug_for(retry ? 3900 : 1400);
      assert(v_destroys == 0);
      v_stuck_wid = 0;
      after_reads(after, display_is_back);
      v_judge = judge_replug;
      run_ms(200);
      v_judge = NULL;
      if (v_reads_left >= 0) break;
      assert(v_destroys <= v_gone_by_replug + 1);
      run_ms(60000);
      int mirrors, workspaces = count_workspaces(g_sp, g_nsp, &mirrors);
      assert(workspaces == 3 && mirrors >= 3 && strcmp(space_of(1), "A") == 0); // the blank space stays, unless it is needed
      const char* const homes[] = {"bB", "aA", "cC"}; // windows 2, 3 and 4
      for (uint32_t w = 0; w < 3; w++) assert(strlen(space_of(w + 2)) == 1 && strchr(homes[w], space_of(w + 2)[0]));
    }
    assert(v_destroys == 3 && after > 20); // the last round had no replug, and the others covered the whole pass
  }
  printf("ok    world: a display that is back early keeps its mirrors\n");
}

// Window 2 cannot leave b at first, and b gets a name before the second pass, which a's absence brings about.
static void test_named_before_retry(void) {
  for (int late = 0; late < 2; late++) {
    world();
    v_remove(v_named("a"));
    v_stuck_wid = 2;
    unplug_for(2000);
    expect("stuck on its mirror", space_of(2), "b");
    v_stuck_wid = 0;
    v_show(v_active = sid_of("b"));
    if (late) names_set("b", "notes"); // as from a names file that could not be read before
    else assert(strncmp(run(2, "rename", "notes"), "ok", 2) == 0);
    expect("record before the second pass", saved(g_pairs_path), late ? "a A\nb B\n" : "a A\n");
    run_ms(20000);
    expect("on a mirror that got a name", space_of(2), "b");
    expect("record after the second pass", saved(g_pairs_path), "a A\n");
    expect("a mirror that got a name", order(), "P A B C b");
  }
  printf("ok    world: a leftover mirror the user names keeps its windows\n");
}

// The space spacesd should pair with v_sp[i], counted on the desktop as it is.
static int true_pair(int i) {
  if (i < 1 || v_ndisp < 2 || v_sp[i].type) return -1;
  int rank = 0, on = 3 - v_sp[i].display;
  for (int j = 1; j < i; j++) if (v_sp[j].display == v_sp[i].display && !v_sp[j].type) rank++;
  for (int j = 1; j < v_nsp; j++) if (v_sp[j].display == on && !v_sp[j].type && rank-- == 0) return j;
  return -1;
}
static int true_primary(void) {
  int i = v_at(v_active);
  if (i < 0 || !v_sp[i].visible)
    for (int d = i < 0 ? 1 : v_sp[i].display, j = 0; j < v_nsp; j++) if (v_sp[j].display == d && v_sp[j].visible) i = j;
  if (i >= 0 && v_sp[i].display == 2 && true_pair(i) >= 0) return true_pair(i);
  return i;
}

static void remember_home(uint64_t sid);
static void judge(int i) {
  struct vspace* s = &v_sp[i];
  if (s->visible) violated("destroyed a space on screen", s->uuid);
  if (s->sid == p_closing) { remember_home(s->sid); p_closing = 0; return; } // Dock moves its windows to another space
  if (s->type) violated("destroyed a fullscreen space", s->uuid);
  for (int w = 0; w < v_nwin; w++) if (v_win[w].sid == s->sid) violated("destroyed a space with a window", s->uuid);
  if (name_for_uuid(s->uuid) || p_name[s->sid][0]) violated("destroyed a named space", s->uuid);
  if (s->sid > v_step_sid) return;
  struct space_pair pairs[MAX_SPACES];
  int n = pairs_parse(saved(g_pairs_path), pairs, MAX_SPACES), k = 0;
  while (k < n && strcmp(pairs[k].mirror, s->uuid) != 0) k++;
  if (k == n) violated("destroyed a space that is not on record", s->uuid);
  if (!v_may_mirror[s->sid]) violated("destroyed a workspace", s->uuid);
  if (v_ndisp == 2 && s->display == 2 && v_named(pairs[k].primary) >= 0)
    violated("destroyed the mirror of a workspace that is still there", s->uuid);
}


static char p_cmd[16];                      // the command that is running
static char p_cmd_of[2][40];                // the workspace it is about, and the space shown with it
static uint64_t p_send_to;                  // where send must put the window
static char p_home[256][2][40];             // by window: the workspace whose space was removed under it

static bool on_record(const char* pairs_text, const char* mirror, char* primary) {
  struct space_pair pairs[MAX_SPACES];
  int n = pairs_parse(pairs_text, pairs, MAX_SPACES);
  for (int k = 0; k < n; k++) {
    if (strcmp(pairs[k].mirror, mirror) != 0) continue;
    if (primary) snprintf(primary, 40, "%s", pairs[k].primary);
    return true;
  }
  return false;
}
// The workspace a space belongs to, by the record before this step and by the one there is now.
static void workspace_of(uint64_t sid, char out[2][40]) {
  const char* uuid = v_sp[v_at(sid)].uuid;
  for (int t = 0; t < 2; t++)
    if (!on_record(t ? saved(g_pairs_path) : p_pairs, uuid, out[t])) snprintf(out[t], 40, "%s", uuid);
}
// Whether sid is one of these workspaces or a mirror of one.
static bool belongs(uint64_t sid, char homes[2][40]) {
  char of[2][40];
  workspace_of(sid, of);
  for (int x = 0; x < 2; x++) {
    if (strcmp(homes[x], v_sp[v_at(sid)].uuid) == 0) return true;
    for (int y = 0; y < 2; y++) if (strcmp(homes[x], of[y]) == 0) return true;
  }
  return false;
}
// While a display change settles, spacesd goes by where the window was before it.
static void note_home(uint32_t wid, uint64_t sid) {
  if (!mirror_busy() || p_home[wid][0][0] == '?') workspace_of(sid, p_home[wid]);
}
static void remember_home(uint64_t sid) {
  for (int w = 0; w < v_nwin; w++) if (v_win[w].sid == sid) note_home(v_win[w].wid, sid);
}
static void displays_change(void) {
  for (int w = 0; w < v_nwin && !mirror_busy(); w++) workspace_of(v_win[w].sid, p_home[v_win[w].wid]);
}

// Apart from send and alt+w, a window goes only between a workspace and its mirror, or back to where a removed space
// had it.
static void judge_window(uint32_t wid, uint64_t from, uint64_t to) {
  if (strcmp(p_cmd, "send") == 0) {
    if (wid != v_focused || to != p_send_to) violated("sent a window to the wrong space", v_sp[v_at(to)].uuid);
    return;
  }
  if (strcmp(p_cmd, "destroy") == 0 && belongs(from, p_cmd_of)) return;
  char home[2][40];
  workspace_of(from, home);
  if (belongs(to, home) || belongs(to, p_home[wid])) return;
  trace("window %u goes from %s to %s", wid, v_sp[v_at(from)].uuid, v_sp[v_at(to)].uuid);
  violated("moved a window to another workspace", v_sp[v_at(to)].uuid);
}

static void judge_space(int i, bool carried) {
  struct vspace* s = &v_sp[i];
  if (s->sid > v_step_sid) return;
  if (strcmp(p_cmd, "move") == 0 && !carried && belongs(s->sid, p_cmd_of)) return;
  bool mirror = on_record(saved(g_pairs_path), s->uuid, NULL);
  if (!carried && mirror && s->display == 2) return;                           // put back in its workspace's order
  if (carried && s->display == 2 && (!mirror || p_name[s->sid][0])) return;     // the user's, pulled home on a connect
  violated(carried ? "carried a space to the other display" : "reordered a space", s->uuid);
}

static void check_state(void) {
  for (int i = 0; i < v_nsp; i++) if (v_sp[i].display == 2) v_may_mirror[v_sp[i].sid] = true;
  char now[sizeof(p_pairs)];
  snprintf(now, sizeof(now), "%s", saved(g_pairs_path));
  if (strcmp(now, p_pairs) != 0) {
    struct space_pair old[MAX_SPACES], pairs[MAX_SPACES];
    int nold = pairs_parse(p_pairs, old, MAX_SPACES), n = pairs_parse(now, pairs, MAX_SPACES);
    for (int k = 0; k < n; k++) {
      int o = 0, m = v_named(pairs[k].mirror);
      while (o < nold && (strcmp(old[o].mirror, pairs[k].mirror) != 0 || strcmp(old[o].primary, pairs[k].primary) != 0)) o++;
      if (o < nold || m < 0) continue;
      if (v_sp[m].type) violated("recorded a fullscreen space as a mirror", v_sp[m].uuid);
      if (!v_may_mirror[v_sp[m].sid]) violated("recorded a workspace as a mirror", v_sp[m].uuid);
      int of = v_named(pairs[k].primary), with = true_pair(m);
      if (of >= 0 && with >= 0 && v_sp[m].display == 2 && of != with) violated("recorded a mirror for the wrong workspace", v_sp[m].uuid);
    }
    snprintf(p_pairs, sizeof(p_pairs), "%s", now);
  }
  for (int i = 0; i < v_nsp; i++) {
    const char* got = name_for_uuid(v_sp[i].uuid);
    if (strcmp(got ? got : "", p_name[v_sp[i].sid]) != 0) {
      trace("name is '%s', the user gave '%s'", got ? got : "", p_name[v_sp[i].sid]);
      violated("a space has the wrong name", v_sp[i].uuid);
    }
  }
}

static void step(uint64_t ms) {
  check_state();
  run_ms(ms);
  v_step_sid = v_next_sid;
}
static void command(int argc, const char* a, const char* b) {
  v_step_sid = v_next_sid;
  int p = true_primary(), m = p >= 0 ? true_pair(p) : -1;
  snprintf(p_cmd_of[0], 40, "%s", p >= 0 ? v_sp[p].uuid : "?");
  snprintf(p_cmd_of[1], 40, "%s", m >= 0 && !on_record(saved(g_pairs_path), v_sp[m].uuid, NULL) ? v_sp[m].uuid : "?");
  snprintf(p_cmd, sizeof(p_cmd), "%s", a);
  run(argc, a, b);
  p_cmd[0] = '\0';
  trace("%s %s -> %s", a, argc > 1 ? b : "", v_reply);
}

// The space send wN must put the focused window on: the workspace, or its mirror for a window that is already there.
static uint64_t true_target(int n) {
  for (int i = 1; i < v_nsp; i++) {
    if (v_sp[i].display != 1 || v_sp[i].type || --n > 0) continue;
    int m = true_pair(i);
    return m >= 0 && strcmp(space_of(v_focused), v_sp[i].uuid) == 0 ? v_sp[m].sid : v_sp[i].sid;
  }
  return 0;
}

static void drop_space(int i) {
  remember_home(v_sp[i].sid);
  int to = i > 0 && v_sp[i - 1].display == v_sp[i].display ? i - 1 : i + 1;
  if (to >= v_nsp || v_sp[to].display != v_sp[i].display) return;
  for (int w = 0; w < v_nwin; w++) if (v_win[w].sid == v_sp[i].sid) v_win[w].sid = v_sp[to].sid;
  if (v_active == v_sp[i].sid) v_active = v_sp[to].sid;
  if (v_sp[i].visible) v_show(v_sp[to].sid);
  v_remove(i);
}

static int pick(bool fullscreen) {
  for (int tries = 0; tries < 20 && v_nsp > 1; tries++) {
    int i = 1 + (int)rnd((unsigned)v_nsp - 1);
    if ((v_sp[i].type == 4) == fullscreen) return i;
  }
  return -1;
}

static void arm_fault(void) {
  if (rnd(3) == 0) return;
  int i = 1 + (int)rnd((unsigned)v_nsp - 1), after = (int)(rnd(2) ? rnd(8) : rnd(60)), reads = rnd(3) ? 1 : 0;
  enum fault_kind kind = (enum fault_kind)(1 + rnd(F_KINDS - 1));
  // The one that is seen most: a dying fullscreen space.
  int f = pick(true);
  if (f >= 0 && rnd(2)) { i = f; kind = rnd(2) ? F_WRONG_TYPE : F_UNTYPED; }
  fault(kind, v_sp[i].uuid, after, reads);
  trace("fault: %s, %s, after %d%s", FAULTS[kind], v_sp[i].uuid, after, reads ? "" : ", for 8 ms");
}

static void one_event(int n) {
  char id[16];
  snprintf(id, sizeof(id), "%d", n);
  int i = pick(false), to;
  if (i < 0) { command(2, "create", ""); return; }
  arm_fault();
  switch (rnd(22)) {
  case 0: case 1:
    if (v_nsp > 14) return;
    snprintf(id, sizeof(id), "user%d", n);
    to = v_insert(v_ndisp == 2 && rnd(3) == 0 ? 2 : 1, id, false) ? v_named(id) : 0;
    trace("space %s added on display %d", id, v_sp[to].display);
    break;
  case 2:
    trace("space %s removed", v_sp[i].uuid);
    drop_space(i);
    break;
  case 3: case 4:
    if (v_nwin > 20) return;
    trace("window %d opens on %s", 100 + n, v_sp[i].uuid);
    add_win((uint32_t)(100 + n), v_sp[i].uuid);
    break;
  case 5: case 6:
    if (v_nwin == 0) return;
    to = (int)rnd((unsigned)v_nwin);
    trace("window %u closes", v_win[to].wid);
    v_win[to] = v_win[--v_nwin];
    break;
  case 7: case 8:
    trace("look at %s", v_sp[i].uuid);
    v_show(v_active = v_sp[i].sid);
    break;
  case 9: case 10: {
    if (v_nsp > 14) return;
    const char* name = rnd(2) ? id : "";
    uint64_t before = v_next_sid;
    command(2, "create", name);
    if (strncmp(v_reply, "ok", 2) == 0)
      for (int j = 0; j < v_nsp; j++)
        if (v_sp[j].sid > before && !v_may_mirror[v_sp[j].sid] && !v_sp[j].type) snprintf(p_name[v_sp[j].sid], 16, "%s", name);
    break;
  }
  case 11: case 12: {
    int p = true_primary();
    p_closing = p > 0 && !v_sp[p].type ? v_sp[p].sid : 0;
    command(1, "destroy", NULL);
    p_closing = 0;
    break;
  }
  case 13:
    command(2, "move", rnd(2) ? "left" : "right");
    break;
  case 14: {
    int p = true_primary();
    const char* name = rnd(3) ? id : "";
    command(2, "rename", name);
    if (strncmp(v_reply, "ok", 2) == 0 && p >= 0) snprintf(p_name[v_sp[p].sid], 16, "%s", name);
    break;
  }
  case 15:
    displays_change();
    if (v_ndisp == 2) {
      trace("display unplugged");
      v_ndisp = 1;
      for (int j = 0; j < v_nsp; j++) {
        if (v_sp[j].display == 1) continue;
        v_sp[j].display = 1;
        v_sp[j].visible = false;
      }
    } else {
      trace("display plugged in");
      v_ndisp = 2;
      snprintf(id, sizeof(id), "blank%d", n);
      v_insert(2, id, true);
    }
    on_display_reconfig(2, 0, NULL);
    break;
  case 16:
    displays_change();
    trace("displays reconfigured");
    on_display_reconfig(2, 0, NULL);
    break;
  case 17:
    to = pick(true);
    if (to >= 0) {
      trace("%s leaves fullscreen", v_sp[to].uuid);
      schedule_sync();
      step(rnd(2));
      drop_space(v_named(v_sp[to].uuid));
    } else {
      snprintf(id, sizeof(id), "full%d", n);
      trace("a window on %s enters fullscreen", v_sp[i].uuid);
      uint64_t sid = v_insert(v_sp[i].display, id, false);
      v_sp[v_at(sid)].type = 4;
      v_move(v_at(sid), i + 1);
      add_win((uint32_t)(100 + n), id);
      v_show(v_active = sid);
    }
    break;
  case 18:
    if (v_ndisp < 2 || true_pair(i) < 0 || v_sp[i].visible) return;
    trace("%s dragged to the other display", v_sp[i].uuid);
    {
      struct vspace s = v_sp[i];
      v_remove(i);
      v_sp[v_at(v_insert(3 - s.display, s.uuid, false))].sid = s.sid;
    }
    break;
  case 19:
    if (rnd(2)) { full_resync("wake"); trace("wake"); return; }
    snprintf(v_hang_on, sizeof(v_hang_on), "%s", rnd(3) == 0 ? "--create" : rnd(2) ? "--move" : "--display");
    trace("yabai will hang on %s", v_hang_on);
    return;
  case 20: {
    if (v_nwin == 0) return;
    int ws = 1 + (int)rnd(4);
    v_focused = v_win[rnd((unsigned)v_nwin)].wid;
    p_send_to = true_target(ws);
    snprintf(id, sizeof(id), "w%d", ws);
    trace("window %u on %s has the focus", v_focused, space_of(v_focused));
    command(2, "send", id);
    int at = v_at(p_send_to);
    if (strncmp(v_reply, "ok", 2) == 0 && (at < 0 || strcmp(space_of(v_focused), v_sp[at].uuid) != 0))
      violated("send says ok, but the window is elsewhere", space_of(v_focused));
    if (strncmp(v_reply, "ok", 2) == 0) p_home[v_focused][0][0] = p_home[v_focused][1][0] = '?';
    v_focused = 0;
    break;
  }
  case 21:
    if (v_nwin == 0) return;
    to = (int)rnd((unsigned)v_nwin);
    trace("window %u dragged from %s to %s", v_win[to].wid, space_of(v_win[to].wid), v_sp[i].uuid);
    // While a display change settles, this looks the same as macOS moving the window, which spacesd undoes.
    if (mirror_busy()) note_home(v_win[to].wid, v_win[to].sid);
    else p_home[v_win[to].wid][0][0] = p_home[v_win[to].wid][1][0] = '?';
    v_win[to].sid = v_sp[i].sid;
    break;
  }
  schedule_sync();
}

static void random_run(void) {
  static const uint64_t PAUSES[] = {0, 5, 100, 1000, 2000, 5000, 20000};
  p_rand = p_seed * 2654435761u | 1;
  world();
  snprintf(p_name[sid_of("C")], sizeof(p_name[0]), "mail");
  snprintf(p_pairs, sizeof(p_pairs), "%s", saved(g_pairs_path));
  v_faults_hit = 0;
  v_step_sid = v_next_sid;
  v_judge = judge;
  v_judge_window = judge_window;
  v_judge_space = judge_space;
  for (int w = 0; w < 256; w++) p_home[w][0][0] = p_home[w][1][0] = '?'; // no space has this UUID
  v_after_step = check_state;
  keep_sweeping();
  for (int n = 0; n < 25; n++) {
    v_fault.kind = F_NONE;
    if (v_silent && rnd(3) == 0) { trace("yabai answers again"); yabai_wakes(); }
    one_event(n);
    step(PAUSES[rnd(7)]);
    trace("%s", order());
  }
  v_fault.kind = F_NONE;
  yabai_wakes();
  settle();
  check_state();
  if (v_ndisp < 2) return;

  // Once things are quiet, a reconnect gives every workspace a mirror, and hotkeys work.
  trace("displays reconfigured, all quiet");
  on_display_reconfig(2, 0, NULL);
  step(60000);
  int mirrors = 0, workspaces = 0;
  for (int i = 1; i < v_nsp; i++) if (!v_sp[i].type) (*(v_sp[i].display == 1 ? &workspaces : &mirrors))++;
  if (mirrors < workspaces && !mirrors_swapped()) violated("a workspace has no mirror", "");
  if (strncmp(run(2, "rename", "end"), "err", 3) == 0) violated("a command is refused", v_reply);
}

// Each run has a process of its own, so that its seed alone repeats it.
static void test_rule(void) {
  const char *seed = getenv("WORLD_SEED"), *count = getenv("WORLD_RUNS");
  unsigned from = seed ? (unsigned)atoi(seed) : 1, runs = seed ? 1 : count ? (unsigned)atoi(count) : 1000;
  int faults = 0, destroys = 0;
  enum { AT_ONCE = 4 };
  struct { pid_t pid; int fd; } child[AT_ONCE];
  for (unsigned at = from; at < from + runs; at += AT_ONCE) {
    int n = 0;
    bool failed = false;
    fflush(stdout);
    for (p_seed = at; n < AT_ONCE && p_seed < from + runs; p_seed++, n++) {
      int fd[2];
      assert(pipe(fd) == 0);
      child[n].pid = fork();
      assert(child[n].pid >= 0);
      if (child[n].pid == 0) {
        size_t names = strlen(g_names_path), pairs = strlen(g_pairs_path);
        snprintf(g_names_path + names, sizeof(g_names_path) - names, ".%u", p_seed);
        snprintf(g_pairs_path + pairs, sizeof(g_pairs_path) - pairs, ".%u", p_seed);
        random_run();
        unlink(g_names_path);
        unlink(g_pairs_path);
        int mine[2] = {v_faults_hit, v_destroys};
        _exit(write(fd[1], mine, sizeof(mine)) == sizeof(mine) ? 0 : 1);
      }
      close(fd[1]);
      child[n].fd = fd[0];
    }
    for (int k = 0; k < n; k++) {
      int got[2] = {0}, status = 0;
      bool ok = read(child[k].fd, got, sizeof(got)) == sizeof(got);
      close(child[k].fd);
      assert(waitpid(child[k].pid, &status, 0) == child[k].pid);
      faults += got[0];
      destroys += got[1];
      if (ok && status == 0) continue;
      printf("FAIL  world: random run %u; repeat with WORLD_SEED=%u WORLD_LOG=1 bin/world_test\n", at + (unsigned)k, at + (unsigned)k);
      failed = true;
    }
    if (failed && !getenv("WORLD_KEEP_GOING")) exit(1);
  }
  printf("ok    world: %u random runs, %d wrong answers, %d spaces destroyed, all by the rule\n", runs, faults, destroys);
}

static void test_latency(void) {
  // Steady-state create/destroy must not stack redundant sleeps on top of the two-read settle guards.
  world();
  v_ndisp = 1;
  mirror_init_displays(1);
  while (v_nsp > 4) v_remove(v_nsp - 1);
  v_show(v_active = sid_of("A"));
  rebuild_spaces();
  uint64_t t0 = v_us;
  expect("1d create", run(2, "create", "fast"), "ok: created fast");
  uint64_t c1 = (v_us - t0) / 1000;
  v_show(v_active = sid_of("C"));
  t0 = v_us;
  expect("1d destroy", run(1, "destroy", NULL), "ok");
  uint64_t d1 = (v_us - t0) / 1000;
  if (c1 > 60 || d1 > 60) {
    fprintf(stderr, "FAIL  world: 1-display sleep budget exceeded (create=%llums destroy=%llums)\n",
            (unsigned long long)c1, (unsigned long long)d1);
    abort();
  }

  world();
  t0 = v_us;
  expect("2d create", run(2, "create", "fast"), "ok: created fast");
  uint64_t c2 = (v_us - t0) / 1000;
  t0 = v_us;
  expect("2d destroy", run(1, "destroy", NULL), "ok");
  uint64_t d2 = (v_us - t0) / 1000;
  if (c2 > 130 || d2 > 130) {
    fprintf(stderr, "FAIL  world: 2-display sleep budget exceeded (create=%llums destroy=%llums)\n",
            (unsigned long long)c2, (unsigned long long)d2);
    abort();
  }
  printf("ok    world: create/destroy sleep budgets stay tight (1d %llu/%llums, 2d %llu/%llums)\n",
         (unsigned long long)c1, (unsigned long long)d1,
         (unsigned long long)c2, (unsigned long long)d2);
}

static void test_pin(void) {
  world();
  // No focused window -> refused.
  expect("pin without focus", run(1, "pin", NULL), "err: no focused window");

  // Pin and unpin a normal window: creates, tracks, hides when off-screen, and destroys its border.
  v_focused = 1;
  expect("pin on", run(1, "pin", NULL), "ok: window 1 pinned");
  assert(v_win[0].above && v_win[0].sticky && g_npinned == 1 && v_pin_borders_live == 1 && v_pin_border_visible);
  v_frame = CGRectMake(120, 90, 640, 480);
  run_ms(32);
  assert(v_pin_border_updates > 0 && v_pin_border_rect.origin.x == 120 && v_pin_border_rect.size.width == 640);
  v_win[0].offscreen = true;
  run_ms(32);
  assert(!v_pin_border_visible && v_pin_borders_live == 1);
  v_win[0].offscreen = false;
  run_ms(32);
  assert(v_pin_border_visible);
  expect("pin off", run(1, "pin", NULL), "ok: window 1 unpinned");
  assert(!v_win[0].above && !v_win[0].sticky && g_npinned == 0 && v_pin_borders_live == 0);

  // Closing a pinned window prunes its border automatically on the next tracking tick.
  expect("pin on for close", run(1, "pin", NULL), "ok: window 1 pinned");
  assert(g_npinned == 1 && v_pin_borders_live == 1);
  struct vwin saved_w0 = v_win[0];
  v_win[0] = v_win[--v_nwin];
  run_ms(32);
  assert(g_npinned == 0 && v_pin_borders_live == 0);
  v_win[v_nwin++] = v_win[0];
  v_win[0] = saved_w0;
  v_win[0].above = v_win[0].sticky = false;

  // External unpin (outside spacesd) prunes the border on reconcile.
  expect("pin on for reconcile", run(1, "pin", NULL), "ok: window 1 pinned");
  assert(g_npinned == 1 && v_pin_borders_live == 1);
  v_win[0].sticky = false;
  rebuild_windows();
  pin_borders_reconcile();
  assert(g_npinned == 0 && v_pin_borders_live == 0);
  v_win[0].above = false;

  // AX fallback unpins a sticky window even when yabai drops its focused-window cache after a Space switch.
  expect("pin on again", run(1, "pin", NULL), "ok: window 1 pinned");
  v_yabai_no_focused = true;
  v_ax_focused = 1;
  expect("pin off via AX fallback", run(1, "pin", NULL), "ok: window 1 unpinned");
  assert(!v_win[0].above && !v_win[0].sticky);
  v_yabai_no_focused = false;
  v_ax_focused = 0;

  // Native fullscreen is refused.
  v_win[0].fullscreen = true;
  expect("pin fullscreen refused", run(1, "pin", NULL), "err: window is in native fullscreen");
  assert(!v_win[0].above && !v_win[0].sticky);
  v_win[0].fullscreen = false;

  // Failure on sticky rolls back sub-layer so a half-pinned window is never left behind.
  snprintf(v_hang_on, sizeof(v_hang_on), "--toggle sticky");
  expect("pin rollback", run(1, "pin", NULL), "err: pin: yabai is not answering");
  v_silent = false;
  v_hang_on[0] = '\0';
  v_late[0] = '\0';
  // Partial state (above only) is cleared cleanly on the next press.
  v_win[0].above = true;
  v_win[0].sticky = false;
  expect("pin clears partial above", run(1, "pin", NULL), "ok: window 1 unpinned");
  assert(!v_win[0].above && !v_win[0].sticky);

  // A sticky window on display 2 must not count as space-owned in win_on_sid, spare_space, or mirror disconnect.
  v_focused = 2; // window 2 sits on mirror b (display 2)
  expect("pin d2 window", run(1, "pin", NULL), "ok: window 2 pinned");
  rebuild_windows();
  assert(win_on_sid(sid_of("a")) == 0 && win_on_sid(sid_of("b")) == 0 && win_on_sid(sid_of("c")) == 0);
  char why[128] = "";
  assert(spare_space(sid_of("c"), why, sizeof(why)) >= 0);
  expect("unpin d2 window", run(1, "pin", NULL), "ok: window 2 unpinned");
  assert(g_npinned == 0 && v_pin_borders_live == 0);

  printf("ok    world: pin toggles above+sticky, border lifecycle, AX fallback, rollback, and sticky space-emptiness guards\n");
}

int main(void) {
  assert(mkdtemp(dir));
  snprintf(g_pairs_path, sizeof(g_pairs_path), "%s/mirrors", dir);
  snprintf(g_names_path, sizeof(g_names_path), "%s/names", dir);
  snprintf(g_old_names_path, sizeof(g_old_names_path), "%s/none", dir);
  if (!getenv("WORLD_LOG")) assert(freopen("/dev/null", "w", stderr) && setvbuf(stderr, NULL, _IOFBF, 1 << 16) == 0);
  test_rule();
  test_wrong_target();
  test_send();
  test_window_snapshot();
  test_failed_scan();
  test_close_and_reconfigure();
  test_replug_midway();
  test_named_before_retry();
  test_move();
  test_create();
  test_destroy();
  test_sweep();
  test_displays();
  test_mismatch();
  test_unsaved_record();
  test_unsaved_create();
  test_spare();
  test_frames();
  test_snaps();
  test_fullscreen();
  test_names();
  test_pin();
  test_latency();
  unlink(g_pairs_path);
  unlink(g_names_path);
  rmdir(dir);
  printf("all world tests passed\n");
  return 0;
}
