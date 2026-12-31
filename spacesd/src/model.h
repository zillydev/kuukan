// model.h — pure data structures and algorithms shared by spacesd and unit tests.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define PINNED 1       // space 1 = messaging space: excluded from numbering/pairing
#define ITEM_MAX_MC 22 // sketchybarrc creates space.2..space.22
#define MAX_SPACES 64
#define MAX_WINDOWS 512
#define MAX_NAMES 64
#define MAX_CCM 256
#define MAX_PINNED 16

struct sp {
  uint64_t sid;
  char uuid[40];
  int display;         // arrangement index, 1-based
  uint32_t display_id; // CGDirectDisplayID
  int mc;              // global mission-control index
  bool visible;
  bool fullscreen;     // a window's native fullscreen space: listed among the others, but no workspace or mirror
  bool unsure;         // listed without a type or a UUID, so it may be a fullscreen space or one coming or going
  int num;             // workspace number on the bar (display 1 past PINNED), or 0
  int pair;            // partner index in space table, or -1
};

struct space_pair {
  char mirror[40];
  char primary[40];
};

struct sid_set {
  uint64_t sid[2 * MAX_SPACES];
  int n;
};

struct win {
  uint32_t wid;
  uint64_t sid;
  pid_t pid;
  bool sticky;
  char app[48];
};

struct name_entry {
  char uuid[40];
  char name[64];
};

struct badge {
  char app[48];
  char label[24];
};

struct destroy_plan {
  bool allowed;
  int d1_target;     // index on p's display to switch to before destroy (-1 if none)
  int mirror;        // mirror index to destroy after p (-1 if none or last on its display)
  int mirror_target; // index on mirror's display to switch to before destroy (-1 if none)
};

enum cli_mode { CLI_DAEMON = 0, CLI_CLIENT = 1, CLI_HELP = 2, CLI_ERR = 3 };

struct rect {
  double x, y, w, h;
};

struct theater_entry {
  char uuid[40];
  uint32_t wid;
  bool has_saved_frame;
  bool was_tiled;
  struct rect saved_frame;
  uint64_t settle_gen;
  void* panel; // opaque NSPanel* (NULL in unit/replay tests)
};

struct pin_entry {
  uint32_t wid;
  struct rect frame;
  bool visible;
  char color[16];
  void* panel; // opaque NSPanel* (NULL in unit/replay tests)
};

enum theater_bar_mode {
  THEATER_BAR_ALL_NORMAL = 0,
  THEATER_BAR_PARTIAL = 1,
  THEATER_BAR_ALL_THEATER = 2,
};

struct zwin {
  uint32_t wid;
  pid_t pid;
  bool is_front;
};

struct autofocus_state {
  uint64_t active_sid;
  pid_t front_pid;
  bool had_window;
  pid_t terminating_pid;

  bool pending;
  uint64_t pending_seq;
  uint64_t pending_sid;
  pid_t pending_pid;
  uint64_t pending_gen;
  uint64_t pending_app_gen;
};

void buf_appendf(char* buf, size_t cap, size_t* off, const char* fmt, ...)
    __attribute__((format(printf, 4, 5)));
// Fills in num and pair.
void pair_spaces(struct sp* sp, int nsp, int ndisplays);
// The space the bar numbers n (from 1) on display 1, or -1.
int workspace_index(const struct sp* sp, int nsp, int n);
// The last space on a display that is not a fullscreen one, or -1.
int last_space_on(const struct sp* sp, int nsp, int display);
// Sets, or for an empty name clears, uuid's name in tbl (MAX_NAMES entries, oldest first); true if tbl changed.
// A full table drops its oldest name of an unlisted space; until then such names stay, as the space may only be away.
bool names_put(struct name_entry* tbl, int* n, const char* uuid, const char* name,
               const struct sp* sp, int nsp);
// The one workspace or mirror listed that is not in seen, or -1 if there is none or more than one.
int find_new_space_in(const struct sp* sp, int nsp, const struct sid_set* seen);
void sid_set_add(struct sid_set* set, const struct sp* sp, int nsp);
// Every space has a type and an identifier, and none is listed twice: the list can be trusted to say what is there.
bool spaces_sound(const struct sp* sp, int nsp);
// The same spaces in the same places, whichever are on screen.
bool spaces_same(const struct sp* a, int na, const struct sp* b, int nb);
int count_workspaces(const struct sp* sp, int nsp, int* mirrors);

// The pair file: "mirror primary" UUIDs per line, "-" for an unknown primary and "first" for an empty UUID.
int pairs_parse(const char* text, struct space_pair* out, int max);
void pairs_append(char* buf, size_t cap, size_t* off, const char* mirror, const char* primary);
// True if recorded mirrors are on display 1 and their primaries on display 2, and no pair is the right way round.
bool pairs_swapped(const struct sp* sp, int nsp, const struct space_pair* pairs, int n);
// A surplus space on display 2 that is a recorded mirror and whose recorded primary is not listed, or -1.
int orphan_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n);
// The space on display 2 that is on record as the mirror of sp[p], or -1.
int recorded_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n, int p);
// The first recorded mirror out of its primary's order, and the space it must take the place of.
bool misplaced_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n, int* from, int* to);
int pick_destroy_neighbor(const struct sp* sp, int nsp, int p);
struct destroy_plan plan_destroy(const struct sp* sp, int nsp, int p, int mirror);
enum cli_mode parse_cli_args(int argc, char* const* argv, bool* shadow);

#define STALE_MS 1000 // a healthy command takes up to about 500 ms, a hung yabai at least 5 s
// False for the commands that do not depend on what was on screen when they were sent.
bool command_expires(const char* name);
// True if a request arrived over STALE_MS into the last stall (a command that took longer than that; zeros for none),
// or waited over STALE_MS with no command starting. Waiting for earlier presses that each ran is fine.
bool request_is_stale(uint64_t received_ms, uint64_t last_start_ms, uint64_t stall_start_ms, uint64_t stall_end_ms,
                      uint64_t now_ms);

struct rect display_usable_rect(struct rect disp, int bar_height);
// win moved and, only where it is larger, shrunk to lie within area.
struct rect fit_rect(struct rect area, struct rect win);
// win, fitted under the bar only if it is wholly off the display, as the live frame is until macOS carries a sent window over.
struct rect rect_onto_display(struct rect disp, int bar_height, struct rect win);
enum snap_area { SNAP_FULL, SNAP_LEFT, SNAP_RIGHT };
// The usable area or a half of it; the right half takes the odd point, so the halves always meet.
struct rect snap_rect(struct rect disp, int bar_height, enum snap_area area);
// Apps that size by whole text cells round down, up to a cell short, or to the nearest (Terminal), up to half a cell over.
#define CELL_SLACK 64.0
bool frame_reached(struct rect want, struct rect got);
// A window of that size centred in the usable area, from its top left corner if it is larger.
struct rect center_rect(struct rect disp, int bar_height, double win_w, double win_h);
int theater_find(const struct theater_entry* tbl, int n, const char* uuid);
struct theater_entry* theater_add(struct theater_entry* tbl, int* n, int cap, const char* uuid);
bool theater_remove(struct theater_entry* tbl, int* n, const char* uuid, struct theater_entry* out);
int pin_find(const struct pin_entry* tbl, int n, uint32_t wid);
struct pin_entry* pin_add(struct pin_entry* tbl, int* n, int cap, uint32_t wid);
bool pin_remove(struct pin_entry* tbl, int* n, uint32_t wid, struct pin_entry* out);
enum theater_bar_mode theater_bar_plan(const struct sp* sp, int nsp, int ndisplays,
                                       const struct theater_entry* tbl, int ntbl,
                                       char* normal_csv, size_t csv_cap);

bool autofocus_has_front_window(const struct zwin* zlist, int nz, pid_t front_pid,
                                const uint32_t* skip_wids, int nskip);
int autofocus_pick_candidates(const struct zwin* zlist, int nz,
                              pid_t front_pid, pid_t self_pid,
                              const uint32_t* skip_wids, int nskip,
                              struct zwin* out, int cap);
void autofocus_on_space_sync(struct autofocus_state* st, uint64_t active_sid,
                             pid_t front_pid, bool has_window);
void autofocus_on_app_activated(struct autofocus_state* st, uint64_t active_sid,
                                pid_t front_pid, bool has_window);
void autofocus_on_app_terminated(struct autofocus_state* st, pid_t pid);
void autofocus_on_app_hidden(struct autofocus_state* st, pid_t pid);
bool autofocus_on_window_event(struct autofocus_state* st,
                               uint64_t active_sid, pid_t front_pid, pid_t self_pid,
                               bool app_alive, bool busy, bool has_window,
                               uint64_t gen, uint64_t app_gen, uint64_t* out_seq);
bool autofocus_should_focus_on_settle(struct autofocus_state* st, uint64_t seq,
                                      uint64_t active_sid, pid_t front_pid, pid_t self_pid,
                                      bool app_alive, bool busy, bool has_window,
                                      uint64_t gen, uint64_t app_gen);
