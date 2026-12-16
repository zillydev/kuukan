// autofocus.h — auto-focus topmost remaining window on active Space when active app loses its last window there.
#pragma once
#include <stdint.h>
#include <unistd.h>

#define AUTOFOCUS_SETTLE_MS 50
#define AUTOFOCUS_RECHECK_MS 25
#define AUTOFOCUS_DESTROY_RECHECKS 14
#define AUTOFOCUS_MINIMIZE_RECHECKS 24

void autofocus_init(void);
void autofocus_space_sync(void);
void autofocus_refresh_watch(void);
void autofocus_app_activated(pid_t pid);
void autofocus_app_terminated(pid_t pid);
void autofocus_app_hidden(pid_t pid);
void autofocus_window_event(pid_t pid, uint32_t wid, const char* kind);
