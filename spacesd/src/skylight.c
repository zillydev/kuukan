#include "skylight.h"
#include "model.h"
#include "papp.h"
#include <libproc.h>
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

extern AXError _AXUIElementGetWindow(AXUIElementRef ref, uint32_t* wid);

#define kCPSUserGenerated 0x200
extern CGError SLSGetConnectionPSN(int cid, ProcessSerialNumber* psn);
extern CGError _SLPSSetFrontProcessWithOptions(ProcessSerialNumber* psn,
                                               uint32_t wid, uint32_t mode);
extern CGError _SLPSGetFrontProcess(ProcessSerialNumber* psn);

// Front-process handoff via the exported SkyLight symbol (yabai
// window_manager.c:1320). Not the Dock setFrontWindow offset — this is a
// stable symbol, no version scanning. No synthetic events, no app reopen.
bool sls_window_set_front(uint32_t wid) {
  int wcid = 0;
  if (SLSGetWindowOwner(g_cid, wid, &wcid) != kCGErrorSuccess || !wcid)
    return false;
  ProcessSerialNumber psn = {0};
  if (SLSGetConnectionPSN(wcid, &psn) != kCGErrorSuccess) return false;
  return _SLPSSetFrontProcessWithOptions(&psn, wid, kCPSUserGenerated)
         == kCGErrorSuccess;
}


// Compared by PSN on both sides (yabai window_manager_focused_application), so a PWA's
// helper-vs-app pid ambiguity cannot give a false answer.
bool sls_window_is_front(uint32_t wid) {
  int wcid = 0;
  if (SLSGetWindowOwner(g_cid, wid, &wcid) != kCGErrorSuccess || !wcid) return false;
  ProcessSerialNumber wpsn = {0}, fpsn = {0};
  if (SLSGetConnectionPSN(wcid, &wpsn) != kCGErrorSuccess) return false;
  if (_SLPSGetFrontProcess(&fpsn) != kCGErrorSuccess) return false;
  return wpsn.highLongOfPSN == fpsn.highLongOfPSN
         && wpsn.lowLongOfPSN == fpsn.lowLongOfPSN;
}

// Top-most normal (layer 0) on-screen window id, or 0, skipping any wid in skip.
uint32_t sls_frontmost_window(const uint32_t* skip, int nskip) {
  CFArrayRef wl = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID);
  if (!wl) return 0;
  uint32_t top = 0;
  for (CFIndex i = 0; i < CFArrayGetCount(wl); i++) {
    CFDictionaryRef w = CFArrayGetValueAtIndex(wl, i);
    CFNumberRef lv = CFDictionaryGetValue(w, kCGWindowLayer);
    int layer = 99;
    if (lv) CFNumberGetValue(lv, kCFNumberIntType, &layer);
    if (layer != 0) continue; // skip menubar/bar/overlays
    CFNumberRef n = CFDictionaryGetValue(w, kCGWindowNumber);
    uint32_t wid = 0;
    if (!n || !CFNumberGetValue(n, kCFNumberSInt32Type, &wid) || wid == 0) continue;
    bool ignored = false;
    for (int k = 0; k < nskip; k++) {
      if (skip[k] == wid) { ignored = true; break; }
    }
    if (ignored) continue;
    top = wid;
    break;
  }
  CFRelease(wl);
  return top;
}

bool sls_window_live_state(uint32_t wid, CGRect* frame, bool* onscreen) {
  if (wid == 0) return false;
  CFArrayRef wl = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, wid);
  if (!wl) return false;
  bool found = false;
  if (CFArrayGetCount(wl) > 0) {
    CFDictionaryRef d = CFArrayGetValueAtIndex(wl, 0);
    CGRect r = CGRectZero;
    CFDictionaryRef bd = CFDictionaryGetValue(d, kCGWindowBounds);
    if (bd && CGRectMakeWithDictionaryRepresentation(bd, &r) && r.size.width >= 1.0 && r.size.height >= 1.0) {
      if (frame) *frame = r;
      bool on = false;
      CFBooleanRef on_ref = CFDictionaryGetValue(d, kCGWindowIsOnscreen);
      if (on_ref && on_ref == kCFBooleanTrue) on = true;
      CFNumberRef av = CFDictionaryGetValue(d, kCGWindowAlpha);
      double alpha = 1.0;
      if (av) CFNumberGetValue(av, kCFNumberDoubleType, &alpha);
      if (onscreen) *onscreen = on && alpha > 0.0;
      found = true;
    }
  }
  CFRelease(wl);
  return found;
}

int g_cid = 0;

static sls_space_cb g_space_cb = NULL;

// Signature per SLSRegisterNotifyProc usage in sketchybar sketchybar.c:187.
static void space_events(uint32_t event, void* data, size_t data_length, void* context) {
  (void)event; (void)data; (void)data_length; (void)context;
  if (g_space_cb) g_space_cb();
}

void sls_init(void) {
  g_cid = SLSMainConnectionID();
}

void sls_register_space_notifications(sls_space_cb cb) {
  g_space_cb = cb;
  SLSRegisterNotifyProc((void*)space_events, 1327, NULL);
  SLSRegisterNotifyProc((void*)space_events, 1328, NULL);
}

// The synthetic key-window events yabai posts (window_manager_make_key_window): set_front alone
// changes only the front process, which apps that gate on real activation show as inactive.
extern CGError SLPSPostEventRecordTo(ProcessSerialNumber* psn, uint8_t* bytes);
void sls_window_make_key(uint32_t wid) {
  int wcid = 0;
  if (SLSGetWindowOwner(g_cid, wid, &wcid) != kCGErrorSuccess || !wcid) return;
  ProcessSerialNumber psn = {0};
  if (SLSGetConnectionPSN(wcid, &psn) != kCGErrorSuccess) return;
  uint8_t bytes[0xf8] = {0};
  bytes[0x04] = 0xf8;
  bytes[0x3a] = 0x10;
  memcpy(bytes + 0x3c, &wid, sizeof(uint32_t));
  memset(bytes + 0x20, 0xff, 0x10);
  bytes[0x08] = 0x01;
  SLPSPostEventRecordTo(&psn, bytes);
  bytes[0x08] = 0x02;
  SLPSPostEventRecordTo(&psn, bytes);
}

#define AX_TIMEOUT_S 0.5f

// The app's element (in *app) and wid's window element, both to be released; NULL, with *app NULL, if either is missing.
static AXUIElementRef ax_copy_window(pid_t pid, uint32_t wid, AXUIElementRef* app) {
  *app = NULL;
  if (!AXIsProcessTrusted()) return NULL;
  AXUIElementRef a = AXUIElementCreateApplication(pid);
  if (!a) return NULL;
  AXUIElementSetMessagingTimeout(a, AX_TIMEOUT_S);
  CFArrayRef windows = NULL;
  AXUIElementRef found = NULL;
  if (AXUIElementCopyAttributeValue(a, kAXWindowsAttribute, (CFTypeRef*)&windows) == kAXErrorSuccess && windows) {
    for (CFIndex i = 0; i < CFArrayGetCount(windows) && !found; i++) {
      AXUIElementRef w = (AXUIElementRef)CFArrayGetValueAtIndex(windows, i);
      uint32_t wwid = 0;
      if (_AXUIElementGetWindow(w, &wwid) == kAXErrorSuccess && wwid == wid)
        found = (AXUIElementRef)CFRetain(w);
    }
    CFRelease(windows);
  }
  if (!found) { CFRelease(a); return NULL; }
  // A timeout set on the app's element does not carry over to its windows.
  AXUIElementSetMessagingTimeout(found, AX_TIMEOUT_S);
  *app = a;
  return found;
}

static bool ax_flag(AXUIElementRef e, CFStringRef attr) {
  CFTypeRef v = NULL;
  if (AXUIElementCopyAttributeValue(e, attr, &v) != kAXErrorSuccess || !v) return false;
  bool on = v == kCFBooleanTrue;
  CFRelease(v);
  return on;
}

// Since macOS 14 only Accessibility drives an app's AppKit activation (coloured traffic lights,
// keyboard input); the window-server calls do not. False without the Accessibility grant.
static bool ax_focus_impl(pid_t pid, uint32_t wid, bool skip_minimized) {
  AXUIElementRef app, w = ax_copy_window(pid, wid, &app);
  if (!w) return false;
  bool ok = !(skip_minimized && ax_flag(w, kAXMinimizedAttribute));
  if (ok) {
    // Set main + raise before AXFrontmost so an app with windows on other Spaces
    // focuses this window on the current Space without triggering a Space switch.
    AXUIElementSetAttributeValue(w, kAXMainAttribute, kCFBooleanTrue);
    AXUIElementPerformAction(w, kAXRaiseAction);
    AXUIElementSetAttributeValue(app, kAXFrontmostAttribute, kCFBooleanTrue);
  }
  CFRelease(w);
  CFRelease(app);
  return ok;
}

static bool ax_place(pid_t pid, uint32_t wid, CGPoint origin, const CGSize* sz, bool must_resize) {
  AXUIElementRef app, w = ax_copy_window(pid, wid, &app);
  if (!w) return false;
  CFTypeRef size = sz ? AXValueCreate(kAXValueTypeCGSize, sz) : NULL;
  CFTypeRef pos = AXValueCreate(kAXValueTypeCGPoint, &origin);
  // Apps in enhanced mode animate the change and end up elsewhere (yabai misc/helpers.h:524).
  CFStringRef enhanced = CFSTR("AXEnhancedUserInterface");
  bool eui = ax_flag(app, enhanced);
  if (eui) AXUIElementSetAttributeValue(app, enhanced, kCFBooleanFalse);
  // macOS clamps a size to the screen the window is on, so set it before and after the move (yabai window_manager.c:731).
  AXError sized = size ? AXUIElementSetAttributeValue(w, kAXSizeAttribute, size) : kAXErrorSuccess;
  bool ok = (must_resize ? sized == kAXErrorSuccess : sized != kAXErrorCannotComplete)
      && AXUIElementSetAttributeValue(w, kAXPositionAttribute, pos) == kAXErrorSuccess;
  if (ok && size) AXUIElementSetAttributeValue(w, kAXSizeAttribute, size);
  if (eui) AXUIElementSetAttributeValue(app, enhanced, kCFBooleanTrue);
  if (size) CFRelease(size);
  CFRelease(pos);
  CFRelease(w);
  CFRelease(app);
  return ok;
}

// Apple publishes no constant for it (yabai window.h:4).
#define AX_FULLSCREEN CFSTR("AXFullScreen")

enum ax_fullscreen sls_window_ax_fullscreen(pid_t pid, uint32_t wid) {
  AXUIElementRef app, w = ax_copy_window(pid, wid, &app);
  if (!w) return AX_FULLSCREEN_UNKNOWN;
  Boolean settable = false;
  AXError err = AXUIElementIsAttributeSettable(w, AX_FULLSCREEN, &settable);
  enum ax_fullscreen state = AX_FULLSCREEN_UNKNOWN;
  CFTypeRef v = NULL;
  if (err != kAXErrorCannotComplete && (err != kAXErrorSuccess || !settable)) {
    state = AX_FULLSCREEN_NONE;
  } else if (err == kAXErrorSuccess && AXUIElementCopyAttributeValue(w, AX_FULLSCREEN, &v) == kAXErrorSuccess && v) {
    state = v == kCFBooleanTrue ? AX_FULLSCREEN_ON : AX_FULLSCREEN_OFF;
    CFRelease(v);
  }
  CFRelease(w);
  CFRelease(app);
  return state;
}

// As yabai does it (window_manager.c:2303), without its focus call and its waits for the animation.
bool sls_window_ax_set_fullscreen(pid_t pid, uint32_t wid, bool on) {
  AXUIElementRef app, w = ax_copy_window(pid, wid, &app);
  if (!w) return false;
  AXError err = AXUIElementSetAttributeValue(w, AX_FULLSCREEN, on ? kCFBooleanTrue : kCFBooleanFalse);
  CFRelease(w);
  CFRelease(app);
  return err == kAXErrorSuccess;
}

uint32_t sls_ax_focused_window(pid_t pid) {
  if (pid <= 0 || !AXIsProcessTrusted()) return 0;
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  if (!app) return 0;
  AXUIElementSetMessagingTimeout(app, AX_TIMEOUT_S);
  AXUIElementRef win = NULL;
  uint32_t wid = 0;
  if (AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute, (CFTypeRef*)&win) == kAXErrorSuccess && win) {
    _AXUIElementGetWindow(win, &wid);
    CFRelease(win);
  }
  CFRelease(app);
  return wid;
}

bool sls_window_ax_set_frame(pid_t pid, uint32_t wid, CGRect frame) {
  return ax_place(pid, wid, frame.origin, &frame.size, false);
}

bool sls_window_ax_resize(pid_t pid, uint32_t wid, CGRect frame) {
  return ax_place(pid, wid, frame.origin, &frame.size, true);
}

bool sls_window_ax_set_origin(pid_t pid, uint32_t wid, CGPoint origin) {
  return ax_place(pid, wid, origin, NULL, false);
}

bool sls_window_ax_focus(pid_t pid, uint32_t wid) {
  return ax_focus_impl(pid, wid, false);
}

bool sls_window_ax_focus_visible(pid_t pid, uint32_t wid) {
  return ax_focus_impl(pid, wid, true);
}

// Intersect CGWindowList front-to-back on-screen layer-0 windows with sid's suitable
// SkyLight windows (sketchybar app_windows.c:177-222) so other displays, overlays, and
// theater backdrops are excluded.
int sls_space_windows_zorder(uint64_t sid, pid_t front_pid, pid_t self_pid,
                             struct zwin* out, int cap) {
  if (sid == 0 || cap <= 0) return 0;
  uint32_t sid_wids[MAX_WINDOWS];
  pid_t sid_pids[MAX_WINDOWS];
  int nsid = 0;

  CFNumberRef num = CFNumberCreate(NULL, kCFNumberSInt64Type, &sid);
  CFArrayRef space_list = CFArrayCreate(NULL, (const void**)&num, 1,
                                        &kCFTypeArrayCallBacks);
  CFRelease(num);
  uint64_t set_tags = 1, clear_tags = 0;
  CFArrayRef space_wins = SLSCopyWindowsWithOptionsAndTags(
      g_cid, 0, space_list, 0x2, &set_tags, &clear_tags);
  if (space_wins) {
    if (CFArrayGetCount(space_wins) > 0) {
      CFTypeRef query = SLSWindowQueryWindows(g_cid, space_wins, 0x0);
      if (query) {
        CFTypeRef it = SLSWindowQueryResultCopyWindows(query);
        if (it) {
          while (SLSWindowIteratorAdvance(it) && nsid < MAX_WINDOWS) {
            if (!sls_iterator_window_suitable(it)) continue;
            // Bit 60 marks minimized windows in SkyLight window tags (macOS 26/27).
            if (SLSWindowIteratorGetTags(it) & (1ULL << 60)) continue;
            uint32_t wid = SLSWindowIteratorGetWindowID(it);
            int wcid = 0;
            pid_t pid = 0;
            SLSGetWindowOwner(g_cid, wid, &wcid);
            SLSConnectionGetPID(wcid, &pid);
            if (pid <= 0 || pid == self_pid) continue;
            sid_wids[nsid] = wid;
            sid_pids[nsid] = pid;
            nsid++;
          }
          CFRelease(it);
        }
        CFRelease(query);
      }
    }
    CFRelease(space_wins);
  }
  CFRelease(space_list);
  if (nsid == 0) return 0;

  CFArrayRef wl = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID);
  if (!wl) return 0;
  int n = 0;
  for (CFIndex i = 0; i < CFArrayGetCount(wl) && n < cap; i++) {
    CFDictionaryRef d = CFArrayGetValueAtIndex(wl, i);
    CFNumberRef lv = CFDictionaryGetValue(d, kCGWindowLayer);
    int layer = 99;
    if (lv) CFNumberGetValue(lv, kCFNumberIntType, &layer);
    if (layer != 0) continue;
    CFNumberRef av = CFDictionaryGetValue(d, kCGWindowAlpha);
    double alpha = 1.0;
    if (av) CFNumberGetValue(av, kCFNumberDoubleType, &alpha);
    if (alpha <= 0.0) continue;
    CFDictionaryRef bd = CFDictionaryGetValue(d, kCGWindowBounds);
    if (bd) {
      CGRect r = CGRectZero;
      if (CGRectMakeWithDictionaryRepresentation(bd, &r)
          && (r.size.width < 1.0 || r.size.height < 1.0))
        continue;
    }
    CFNumberRef wn = CFDictionaryGetValue(d, kCGWindowNumber);
    uint32_t wid = 0;
    if (!wn || !CFNumberGetValue(wn, kCFNumberSInt32Type, &wid) || wid == 0) continue;
    int match = -1;
    for (int k = 0; k < nsid; k++) {
      if (sid_wids[k] == wid) { match = k; break; }
    }
    if (match < 0) continue;
    out[n].wid = wid;
    out[n].pid = sid_pids[match];
    out[n].is_front = (sid_pids[match] == front_pid) || sls_window_is_front(wid);
    n++;
  }
  CFRelease(wl);
  return n;
}

#define MAX_AX_WINS 128
struct ax_win_entry {
  AXUIElementRef el;
  uint32_t wid;
};
static AXObserverRef g_ax_obs = NULL;
static AXUIElementRef g_ax_app = NULL;
static struct ax_win_entry g_ax_wins[MAX_AX_WINS];
static int g_ax_nwins = 0;
static pid_t g_ax_pid = 0;
static bool g_ax_app_subscribed = false;
static sls_ax_win_cb g_ax_cb = NULL;

static bool ax_sub_ok(AXError err) {
  return err == kAXErrorSuccess || err == kAXErrorNotificationAlreadyRegistered;
}

static uint32_t ax_win_id_cached_or_live(AXUIElementRef w) {
  if (!w) return 0;
  for (int i = 0; i < g_ax_nwins; i++) {
    if (CFEqual(g_ax_wins[i].el, w) && g_ax_wins[i].wid != 0)
      return g_ax_wins[i].wid;
  }
  uint32_t wid = 0;
  if (_AXUIElementGetWindow(w, &wid) == kAXErrorSuccess) return wid;
  return 0;
}

static void ax_watch_window(AXUIElementRef w) {
  if (!g_ax_obs || !w) return;
  for (int i = 0; i < g_ax_nwins; i++) {
    if (CFEqual(g_ax_wins[i].el, w)) {
      if (g_ax_wins[i].wid == 0) {
        uint32_t wid = 0;
        if (_AXUIElementGetWindow(w, &wid) == kAXErrorSuccess) g_ax_wins[i].wid = wid;
      }
      return;
    }
  }
  if (g_ax_nwins >= MAX_AX_WINS) return;
  AXError e_dest = AXObserverAddNotification(g_ax_obs, w, kAXUIElementDestroyedNotification, NULL);
  AXObserverAddNotification(g_ax_obs, w, kAXWindowMiniaturizedNotification, NULL);
  AXObserverAddNotification(g_ax_obs, w, kAXWindowDeminiaturizedNotification, NULL);
  if (ax_sub_ok(e_dest)) {
    uint32_t wid = 0;
    _AXUIElementGetWindow(w, &wid);
    g_ax_wins[g_ax_nwins].el = (AXUIElementRef)CFRetain(w);
    g_ax_wins[g_ax_nwins].wid = wid;
    g_ax_nwins++;
  }
}

// A destroyed AXUIElement can no longer be queried for its wid, so resolve it from our cache via CFEqual.
static uint32_t ax_forget_window(AXUIElementRef w) {
  if (!w) return 0;
  for (int i = 0; i < g_ax_nwins; i++) {
    if (CFEqual(g_ax_wins[i].el, w)) {
      uint32_t wid = g_ax_wins[i].wid;
      CFRelease(g_ax_wins[i].el);
      g_ax_wins[i] = g_ax_wins[--g_ax_nwins];
      return wid;
    }
  }
  return 0;
}

static void ax_watch_current_windows(void) {
  if (!g_ax_obs || !g_ax_app) return;
  CFArrayRef windows = NULL;
  if (AXUIElementCopyAttributeValue(g_ax_app, kAXWindowsAttribute,
                                    (CFTypeRef*)&windows) == kAXErrorSuccess
      && windows) {
    for (CFIndex i = 0; i < CFArrayGetCount(windows); i++) {
      AXUIElementRef w = (AXUIElementRef)CFArrayGetValueAtIndex(windows, i);
      ax_watch_window(w);
    }
    CFRelease(windows);
  }
}

static bool ax_subscribe_app_notifs(void) {
  if (!g_ax_obs || !g_ax_app) return false;
  AXError e1 = AXObserverAddNotification(g_ax_obs, g_ax_app, kAXWindowCreatedNotification, NULL);
  AXError e2 = AXObserverAddNotification(g_ax_obs, g_ax_app, kAXFocusedWindowChangedNotification, NULL);
  AXError e3 = AXObserverAddNotification(g_ax_obs, g_ax_app, kAXMainWindowChangedNotification, NULL);
  AXError e4 = AXObserverAddNotification(g_ax_obs, g_ax_app, kAXWindowMiniaturizedNotification, NULL);
  AXObserverAddNotification(g_ax_obs, g_ax_app, kAXWindowDeminiaturizedNotification, NULL);
  // Some apps do not support every notification; require at least one core focus/lifecycle hook.
  return ax_sub_ok(e1) || ax_sub_ok(e2) || ax_sub_ok(e3) || ax_sub_ok(e4);
}

static void ax_observer_cb(AXObserverRef obs, AXUIElementRef el,
                           CFStringRef notif, void* refcon) {
  (void)refcon;
  if (obs != g_ax_obs || !g_ax_cb) return;
  if (CFEqual(notif, kAXWindowCreatedNotification)) {
    ax_watch_window(el);
    g_ax_cb(g_ax_pid, ax_win_id_cached_or_live(el), "created");
  } else if (CFEqual(notif, kAXUIElementDestroyedNotification)) {
    uint32_t wid = ax_forget_window(el);
    g_ax_cb(g_ax_pid, wid, "destroyed");
  } else if (CFEqual(notif, kAXWindowMiniaturizedNotification)) {
    uint32_t wid = ax_win_id_cached_or_live(el);
    g_ax_cb(g_ax_pid, wid, "miniaturized");
  } else if (CFEqual(notif, kAXWindowDeminiaturizedNotification)) {
    ax_watch_window(el);
    g_ax_cb(g_ax_pid, ax_win_id_cached_or_live(el), "deminiaturized");
  } else if (CFEqual(notif, kAXFocusedWindowChangedNotification)
             || CFEqual(notif, kAXMainWindowChangedNotification)) {
    if (el && g_ax_app && !CFEqual(el, g_ax_app)) ax_watch_window(el);
    g_ax_cb(g_ax_pid, 0, "focus-changed");
  }
}

void sls_ax_unwatch(void) {
  if (g_ax_obs) {
    CFRunLoopRemoveSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(g_ax_obs),
                          kCFRunLoopCommonModes);
    CFRelease(g_ax_obs);
    g_ax_obs = NULL;
  }
  for (int i = 0; i < g_ax_nwins; i++) CFRelease(g_ax_wins[i].el);
  g_ax_nwins = 0;
  if (g_ax_app) {
    CFRelease(g_ax_app);
    g_ax_app = NULL;
  }
  g_ax_pid = 0;
  g_ax_app_subscribed = false;
  g_ax_cb = NULL;
}

bool sls_ax_watch_pid(pid_t pid, sls_ax_win_cb cb) {
  if (pid <= 0 || pid == getpid() || !AXIsProcessTrusted()) {
    sls_ax_unwatch();
    return false;
  }
  if (pid == g_ax_pid && g_ax_obs) {
    g_ax_cb = cb;
    if (!g_ax_app_subscribed) g_ax_app_subscribed = ax_subscribe_app_notifs();
    if (g_ax_app_subscribed) ax_watch_current_windows();
    return g_ax_app_subscribed;
  }
  sls_ax_unwatch();
  AXObserverRef obs = NULL;
  if (AXObserverCreate(pid, ax_observer_cb, &obs) != kAXErrorSuccess || !obs)
    return false;
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  if (!app) {
    CFRelease(obs);
    return false;
  }
  AXUIElementSetMessagingTimeout(app, 0.5f);
  g_ax_obs = obs;
  g_ax_app = app;
  g_ax_pid = pid;
  g_ax_cb = cb;
  g_ax_app_subscribed = ax_subscribe_app_notifs();
  if (g_ax_app_subscribed) ax_watch_current_windows();
  CFRunLoopAddSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(g_ax_obs),
                     kCFRunLoopCommonModes);
  return g_ax_app_subscribed;
}

// True if this process holds Accessibility permission.
bool sls_ax_trusted(void) { return AXIsProcessTrusted(); }

// Register this process in the Accessibility list and show the system prompt
// pointing the user to System Settings to enable it. Safe to call repeatedly.
bool sls_ax_prompt(void) {
  const void* keys[] = {kAXTrustedCheckOptionPrompt};
  const void* vals[] = {kCFBooleanTrue};
  CFDictionaryRef opts = CFDictionaryCreate(NULL, keys, vals, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  bool t = AXIsProcessTrustedWithOptions(opts);
  CFRelease(opts);
  return t;
}

static pid_t dock_pid(void) {
  static _Atomic pid_t cached = 0;
  char name[64];
  pid_t cur = atomic_load_explicit(&cached, memory_order_relaxed);
  if (cur > 0 && proc_name(cur, name, sizeof(name)) > 0
      && strcmp(name, "Dock") == 0)
    return cur;
  pid_t found = 0;
  pid_t pids[4096];
  int n = proc_listallpids(pids, sizeof(pids));
  for (int i = 0; i < n; i++) {
    if (proc_name(pids[i], name, sizeof(name)) > 0 && strcmp(name, "Dock") == 0) {
      struct proc_bsdshortinfo si;
      if (proc_pidinfo(pids[i], PROC_PIDT_SHORTBSDINFO, 0, &si, sizeof(si)) == sizeof(si)
          && si.pbsi_uid == getuid()) {
        found = pids[i];
        break;
      }
    }
  }
  atomic_store_explicit(&cached, found, memory_order_relaxed);
  return found;
}

static void ax_copy_string(AXUIElementRef el, CFStringRef attr, char* buf, size_t sz) {
  buf[0] = '\0';
  CFTypeRef v = NULL;
  if (AXUIElementCopyAttributeValue(el, attr, &v) != kAXErrorSuccess || !v) return;
  if (CFGetTypeID(v) == CFStringGetTypeID())
    CFStringGetCString((CFStringRef)v, buf, (CFIndex)sz, kCFStringEncodingUTF8);
  CFRelease(v);
}

int sls_dock_badges(struct dock_badge* out, int max) {
  if (!AXIsProcessTrusted()) return -1;
  pid_t pid = dock_pid();
  if (pid <= 0) return -1;
  AXUIElementRef dock = AXUIElementCreateApplication(pid);
  if (!dock) return -1;
  // A wedged Dock must not stall the caller (the 5s sweep runs on main).
  AXUIElementSetMessagingTimeout(dock, 0.5f);
  int n = 0;
  CFArrayRef top = NULL;
  if (AXUIElementCopyAttributeValue(dock, kAXChildrenAttribute, (CFTypeRef*)&top)
          == kAXErrorSuccess && top) {
    for (CFIndex i = 0; i < CFArrayGetCount(top); i++) {
      AXUIElementRef list = (AXUIElementRef)CFArrayGetValueAtIndex(top, i);
      CFArrayRef items = NULL;
      if (AXUIElementCopyAttributeValue(list, kAXChildrenAttribute, (CFTypeRef*)&items)
              != kAXErrorSuccess || !items)
        continue;
      for (CFIndex j = 0; j < CFArrayGetCount(items) && n < max; j++) {
        AXUIElementRef it = (AXUIElementRef)CFArrayGetValueAtIndex(items, j);
        ax_copy_string(it, kAXTitleAttribute, out[n].title, sizeof(out[n].title));
        if (!out[n].title[0]) continue;
        ax_copy_string(it, CFSTR("AXStatusLabel"), out[n].label, sizeof(out[n].label));
        n++;
      }
      CFRelease(items);
    }
    CFRelease(top);
  }
  CFRelease(dock);
  return n;
}
