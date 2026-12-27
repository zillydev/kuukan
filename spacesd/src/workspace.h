// workspace.h — public-API fallbacks and helpers via AppKit (pattern:
// sketchybar src/workspace.m).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

// Registers NSWorkspace observers. space_changed doubles as the public-API
// backstop for the private 1327/1328 notifications; woke fires after sleep.
// Callbacks arrive on the main thread.
void workspace_observe(void (*space_changed)(void), void (*woke)(void));
// Registers NSWorkspace app lifecycle observers (activation, termination, hide) on the main thread.
void workspace_observe_apps(void (*app_activated)(pid_t pid),
                            void (*app_terminated)(pid_t pid),
                            void (*app_hidden)(pid_t pid));

// Frontmost running application pid, or 0.
pid_t workspace_frontmost_pid(void);
// True when pid is alive, active, not terminated, and not hidden.
bool workspace_app_is_active_alive(pid_t pid);

// malloc'd localized app name for pid, or NULL.
char* workspace_copy_app_name(pid_t pid);

// Activates the running app whose display or bundle name matches (case-
// insensitive); false if no running app matched.
bool workspace_activate_app(const char* name);

// pid of the running app matching name (display or bundle name), or 0.
pid_t workspace_pid_for_app(const char* name);

// Cooperative AppKit activation of a running app. Only reliably honored once
// the app is already the window-server front process (see cmd_app).
bool workspace_activate_pid(pid_t pid);

// Display bounds in top-left CoreGraphics/yabai coordinates for display_id.
bool workspace_display_bounds(uint32_t display_id, double* x, double* y, double* w, double* h);

// Theater-mode solid-black backdrop panel (below all normal windows, pinned to active Space).
void* workspace_backdrop_create(uint32_t display_id, uint32_t* out_wid);
void workspace_backdrop_resize(void* panel_ptr, uint32_t display_id);
void workspace_backdrop_destroy(void* panel_ptr);

// Click-through floating border ring that follows a pinned window across Spaces.
void* workspace_pin_border_create(double x, double y, double w, double h, const char* argb_hex);
void workspace_pin_border_update(void* panel_ptr, double x, double y, double w, double h,
                                 bool visible, const char* argb_hex);
void workspace_pin_border_destroy(void* panel_ptr);


