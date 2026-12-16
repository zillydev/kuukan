// mirror.h — multi-display mirroring, sync/resync, and display reconfiguration lifecycle.
#pragma once
#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>

void sync_now(void);
void schedule_sync(void);
void full_resync(const char* why);
void mirrors_persist(void);
void mirror_connect_manual(void);
void mirror_disconnect(void);
void mirror_init_displays(int ndisplays);
bool mirror_busy(void);
void on_display_reconfig(CGDirectDisplayID did, CGDisplayChangeSummaryFlags flags, void* user);
