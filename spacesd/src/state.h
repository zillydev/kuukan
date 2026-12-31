// state.h — live daemon tables, persistence paths, and SLS/yabai state helpers.
#pragma once
#include "model.h"
#include "ccm.h"
#include "config.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern struct kuukan_config g_cfg;
extern char g_names_path[512];
extern char g_old_names_path[512];
extern char g_sock_path[512];
extern char g_ccm_path[512];
extern char g_pairs_path[512];
extern bool g_shadow;

extern struct sp g_sp[MAX_SPACES];
extern int g_nsp;
extern int g_ndisplays;

extern struct win g_win[MAX_WINDOWS];
extern int g_nwin;

extern struct name_entry g_names[MAX_NAMES];
extern int g_nnames;

extern struct ccm_session g_ccm[MAX_CCM];
extern int g_nccm;

extern struct badge g_badges[8];
extern int g_nbadges;

extern struct theater_entry g_theater[MAX_SPACES];
extern int g_ntheater;
extern uint64_t g_theater_gen;

extern struct pin_entry g_pinned[MAX_PINNED];
extern int g_npinned;

extern uint64_t g_gen;
extern uint64_t g_app_gen;

void logln(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Main-queue timer hook (dispatch_after in production, virtual clock in offline replay tests).
void spacesd_after_ms(int ms, void (^block)(void));

int sp_by_sid(uint64_t sid);
int sp_by_mc(int mc);
int sp_by_uuid(const char* uuid);
int win_on_sid(uint64_t sid);
int visible_on_display(int display);

#define SETTLE_US 15000 // longer than the 3 to 8 ms a transient SkyLight lie lasts

bool rebuild_spaces(void);
// False if SkyLight did not answer for every space; g_win then keeps the last full answer, which may be out of date,
// so nothing may be destroyed, moved or forgotten by it.
bool rebuild_windows(void);
// Tries that for up to 0.3 s, for a step that gets no second chance.
bool settled_windows(void);
void wait_rebuild(void);
// Reads the list until two in a row are sound and the same, since one alone can be wrong. False if none are, and then
// nothing may be destroyed, moved, named or recorded by what the list says.
bool settled_spaces(void);
// The workspace of the space the user is on, by such a list, or -1.
int settled_primary(void);
// The space with this sid, or -1 only once several lists in a row lack it.
int find_space(uint64_t sid);
void snapshot_spaces(struct sid_set* seen);
// Waits for the one space that appeared since the snapshot; -1 if none did, or if it is unclear which.
int wait_new_space(const struct sid_set* seen);
// The space with this sid if spacesd may destroy it unasked: unnamed, and empty in two lists. Else -1 and why.
int spare_space(uint64_t sid, char* why, size_t whysz);

bool reorder_space(int i, int to, char* err, size_t errsz);
bool carry_space(int i, int display, char* err, size_t errsz);
bool destroy_space(int i, char* err, size_t errsz);
bool destroy_space_to(int i, uint64_t fallback_sid, char* err, size_t errsz);
void move_window(uint32_t wid, int i);
bool yabai_agrees(int i);

const char* name_for_uuid(const char* uuid);
// False while the names on disk are out of date; names_retry_save then tries again.
bool names_set(const char* uuid, const char* name);
// False while the names file is there but unreadable, so that a space without a name may have one.
bool names_known(void);
void names_retry_save(void);
void names_load_or_migrate(void);

bool app_is_running(const char* app);
const char* badge_for_app(const char* app);
void refresh_badges(void);
void theater_sync_spaces(void);
void pin_border_add(uint32_t wid);
void pin_border_remove(uint32_t wid);
void pin_borders_sync(void);
void pin_borders_reconcile(void);
// The 5 s timer's scan. The last table may predate a pin, so pins are judged only by a full answer.
void sweep_windows(void);
