// mirror.h — multi-display mirroring, sync/resync, and display reconfiguration lifecycle.
#pragma once
#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>

void sync_now(void);
void schedule_sync(void);
void full_resync(const char* why);
void mirrors_persist(void);
// Records mirrors that are in use but not on record, also while workspaces and mirrors do not match up.
void mirrors_remember(void);
// The mirror on record for the workspace g_sp[p], or -1. Positions say who is shown together, not whose mirror it is.
int mirror_on_record(int p);
bool mirrors_swapped(void);
// After a move that may not have reached both displays: puts the mirrors back in the order of their recorded primaries.
void mirror_order_unknown(void);
void mirror_connect_manual(void);
void mirror_disconnect(void);
void mirror_init_displays(int ndisplays);
bool mirror_busy(void);
void on_display_reconfig(CGDirectDisplayID did, CGDisplayChangeSummaryFlags flags, void* user);
