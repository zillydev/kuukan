// skylight.h — private SkyLight externs + minimal wrappers.
//
// Every declaration below is copied from a maintained reference so future
// macOS-drift fixes can be diffed mechanically:
//   sketchybar src/misc/extern.h, src/sketchybar.c (notification codes)
//   yabai      src/misc/extern.h, src/space.c (window query pattern)
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

extern int g_cid; // main SLS connection, set by sls_init()

extern int SLSMainConnectionID(void);
extern CGError SLSRegisterNotifyProc(void* callback, uint32_t event, void* context);
extern CFArrayRef SLSCopyManagedDisplaySpaces(int cid);
extern uint64_t SLSManagedDisplayGetCurrentSpace(int cid, CFStringRef display_uuid);
extern uint64_t SLSGetActiveSpace(int cid);
extern int SLSSpaceGetType(int cid, uint64_t sid);
extern CFArrayRef SLSCopyWindowsWithOptionsAndTags(int cid, uint32_t owner, CFArrayRef spaces, uint32_t options, uint64_t* set_tags, uint64_t* clear_tags);
extern CFTypeRef SLSWindowQueryWindows(int cid, CFArrayRef windows, int count);
extern CFTypeRef SLSWindowQueryResultCopyWindows(CFTypeRef query);
extern bool SLSWindowIteratorAdvance(CFTypeRef iterator);
extern uint32_t SLSWindowIteratorGetParentID(CFTypeRef iterator);
extern uint32_t SLSWindowIteratorGetWindowID(CFTypeRef iterator);
extern uint64_t SLSWindowIteratorGetTags(CFTypeRef iterator);
extern uint64_t SLSWindowIteratorGetAttributes(CFTypeRef iterator);
extern CGError SLSGetWindowOwner(int cid, uint32_t wid, int* window_cid);
extern CGError SLSConnectionGetPID(int cid, pid_t* pid);
extern CGError SLSGetWindowBounds(int cid, uint32_t wid, CGRect* frame); // yabai misc/extern.h:13

void sls_init(void);

// Front-process handoff (stable SkyLight symbol). Returns success.
bool sls_window_set_front(uint32_t wid);
// Top-most normal on-screen window id (0 if none), skipping any wid in skip.
uint32_t sls_frontmost_window(const uint32_t* skip, int nskip);
// Focused window id of pid via Accessibility (0 if unavailable).
uint32_t sls_ax_focused_window(pid_t pid);
// Live CG bounds and on-screen visibility for wid via CGWindowList; false if wid no longer exists.
bool sls_window_live_state(uint32_t wid, CGRect* frame, bool* onscreen);
// True when wid's process is the window server's front process (PSN compare).
bool sls_window_is_front(uint32_t wid);
// Deliver real keyboard focus by posting synthetic window-key events.
void sls_window_make_key(uint32_t wid);
// Activate app + make window key via Accessibility (needs the permission).
bool sls_window_ax_focus(pid_t pid, uint32_t wid);
// Same as sls_window_ax_focus, but refuses (returns false) if the window is minimized.
bool sls_window_ax_focus_visible(pid_t pid, uint32_t wid);
// Move and resize via Accessibility. yabai's own resize also re-applies its cached position, which is the old
// display's after a cross-display send.
bool sls_window_ax_set_frame(pid_t pid, uint32_t wid, CGRect frame);
// Same, but a window whose app rejects the size (Calculator) is not moved either: false. An app may still accept a
// size and clamp it, so read the frame back.
bool sls_window_ax_resize(pid_t pid, uint32_t wid, CGRect frame);
// Move only: safe while the window is still resizing, when writing back the size just read would freeze it half-way.
bool sls_window_ax_set_origin(pid_t pid, uint32_t wid, CGPoint origin);
// UNKNOWN: no answer for that window. NONE: it has no native fullscreen (Calculator).
enum ax_fullscreen { AX_FULLSCREEN_UNKNOWN, AX_FULLSCREEN_NONE, AX_FULLSCREEN_OFF, AX_FULLSCREEN_ON };
enum ax_fullscreen sls_window_ax_fullscreen(pid_t pid, uint32_t wid);
// Returns before the Space animation ends. macOS may ignore a change that arrives during one.
bool sls_window_ax_set_fullscreen(pid_t pid, uint32_t wid, bool on);
// True if this process holds Accessibility permission.
bool sls_ax_trusted(void);
// Add this process to the Accessibility list and show the grant prompt.
bool sls_ax_prompt(void);
// Normal on-screen windows on sid in front-to-back z-order (excludes self_pid and non-layer-0).
struct zwin;
int sls_space_windows_zorder(uint64_t sid, pid_t front_pid, pid_t self_pid,
                             struct zwin* out, int cap);
// Single-app Accessibility observer on the currently frontmost process.
// Returns true once app-level notifications are subscribed (false if the app's AX server is not ready yet).
// wid is the affected window's CGWindowID when known (0 otherwise).
typedef void (*sls_ax_win_cb)(pid_t pid, uint32_t wid, const char* kind);
bool sls_ax_watch_pid(pid_t pid, sls_ax_win_cb cb);
void sls_ax_unwatch(void);
// Dock icon titles + badges via Accessibility. Returns the count, or -1
// without the permission or a Dock process.
struct dock_badge;
int sls_dock_badges(struct dock_badge* out, int max);

// Space-change notifications. Codes 1327/1328 are what sketchybar itself
// registers for space changes on macOS 13+ (sketchybar.c:223-226). The
// callback fires on the run loop of the registering thread (main).
typedef void (*sls_space_cb)(void);
void sls_register_space_notifications(sls_space_cb cb);

// Sticky window tag bit (yabai src/osax/payload.m do_window_sticky: 0x800).
#define SLS_WINDOW_TAG_STICKY (1ULL << 11)

// Window filter copied verbatim from sketchybar app_windows.c
// iterator_window_suitable — the battle-tested tag constants.
static inline bool sls_iterator_window_suitable(CFTypeRef iterator) {
  uint64_t tags = SLSWindowIteratorGetTags(iterator);
  uint64_t attributes = SLSWindowIteratorGetAttributes(iterator);
  uint32_t parent_wid = SLSWindowIteratorGetParentID(iterator);
  if (((parent_wid == 0)
        && ((attributes & 0x2)
          || (tags & 0x400000000000000))
        && (((tags & 0x1))
          || ((tags & 0x2)
            && (tags & 0x80000000))))) {
    return true;
  }
  return false;
}
