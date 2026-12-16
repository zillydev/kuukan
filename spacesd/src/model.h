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

struct sp {
  uint64_t sid;
  char uuid[40];
  int display;         // arrangement index, 1-based
  uint32_t display_id; // CGDirectDisplayID
  int mc;              // global mission-control index
  bool visible;
  int pair;            // partner index in space table, or -1
};

struct win {
  uint32_t wid;
  uint64_t sid;
  pid_t pid;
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
void pair_spaces(struct sp* sp, int nsp, int ndisplays);
int find_new_space_in(const struct sp* sp, int nsp, char snapshot[][40], int snap_n);
int pick_destroy_neighbor(const struct sp* sp, int nsp, int p);
struct destroy_plan plan_destroy(const struct sp* sp, int nsp, int p);
enum cli_mode parse_cli_args(int argc, char* const* argv, bool* shadow);

struct rect theater_usable_rect(struct rect disp, int bar_height);
struct rect theater_center_rect(struct rect disp, int bar_height, double win_w, double win_h);
int theater_find(const struct theater_entry* tbl, int n, const char* uuid);
struct theater_entry* theater_add(struct theater_entry* tbl, int* n, int cap, const char* uuid);
bool theater_remove(struct theater_entry* tbl, int* n, const char* uuid, struct theater_entry* out);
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
