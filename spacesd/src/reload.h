// reload.h — applies config.json to the running daemon.
#pragma once

// Loads g_cfg and watches the session-status file it names; the caller repaints.
void config_reload(void);
