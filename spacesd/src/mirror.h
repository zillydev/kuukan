// mirror.h — multi-display mirroring, sync/resync, and display reconfiguration lifecycle.
#pragma once
#include "model.h"
#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>
#include <stdint.h>

void sync_now(void);
void schedule_sync(void);
void full_resync(const char* why);
void mirrors_persist(void);
// Records mirrors that are in use but not on record, also while workspaces and mirrors do not match up.
void mirrors_remember(void);
// Whether the pair file can be saved, to ask before making a mirror: one that is not on record would stay as a workspace
// at the next unplug and get a mirror of its own at the replug.
bool mirrors_recordable(void);
// Records a mirror spacesd has just made at the end of display 2, or destroys it if that fails.
bool mirror_record_new(const struct sp* made);
// The mirror on record for the workspace g_sp[p], or -1. Positions say who is shown together, not whose mirror it is.
int mirror_on_record(int p);
bool mirrors_swapped(void);
// A mirror the user names is theirs from then on. Off the record, it stays safe also when the names cannot be read later.
void mirrors_forget_named(void);
// Notes which windows are on display 2, to put them back after a display change. Not every move sends an event, so the
// 5 s sweep does this too.
void snapshot_mirror_windows(void);
// For a window the user sends elsewhere: a display change that is still settling must not bring it back.
void forget_mirror_window(uint32_t wid);
// For a mirror that is a workspace now, or whose workspace is closed: its windows are not to be put back.
void forget_windows_of(const char* mirror);
// After a move that may not have reached both displays: puts the mirrors back in the order of their recorded primaries.
void mirror_order_unknown(void);
void mirror_connect_manual(void);
void mirror_disconnect(void);
void mirror_init_displays(int ndisplays);
bool mirror_busy(void);
void on_display_reconfig(CGDirectDisplayID did, CGDisplayChangeSummaryFlags flags, void* user);
