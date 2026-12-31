#include "model.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void buf_appendf(char* buf, size_t cap, size_t* off, const char* fmt, ...) {
  if (cap == 0 || *off >= cap - 1) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + *off, cap - *off, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  size_t rem = cap - *off - 1;
  *off += ((size_t)n < rem) ? (size_t)n : rem;
}

void pair_spaces(struct sp* sp, int nsp, int ndisplays) {
  int d1[MAX_SPACES], d2[MAX_SPACES], n1 = 0, n2 = 0;
  for (int i = 0; i < nsp; i++) {
    sp[i].pair = -1;
    sp[i].num = 0;
    if (sp[i].fullscreen) continue;
    if (sp[i].display == 1 && sp[i].mc > PINNED) {
      d1[n1++] = i;
      sp[i].num = n1;
    }
    if (sp[i].display == 2) d2[n2++] = i;
  }
  if (ndisplays < 2) return;
  for (int i = 0; i < n1 && i < n2; i++) {
    sp[d1[i]].pair = d2[i];
    sp[d2[i]].pair = d1[i];
  }
}

int workspace_index(const struct sp* sp, int nsp, int n) {
  if (n < 1) return -1;
  for (int i = 0; i < nsp; i++)
    if (sp[i].num == n) return i;
  return -1;
}

int last_space_on(const struct sp* sp, int nsp, int display) {
  int last = -1;
  for (int i = 0; i < nsp; i++)
    if (sp[i].display == display && !sp[i].fullscreen && (last < 0 || sp[i].mc > sp[last].mc)) last = i;
  return last;
}

static void names_remove(struct name_entry* tbl, int* n, int i) {
  (*n)--;
  memmove(&tbl[i], &tbl[i + 1], sizeof(tbl[0]) * (size_t)(*n - i));
}

bool names_put(struct name_entry* tbl, int* n, const char* uuid, const char* name,
               const struct sp* sp, int nsp) {
  bool clear = !name || !*name;
  int at = 0;
  while (at < *n && strcmp(tbl[at].uuid, uuid) != 0) at++;
  if (clear) {
    if (at == *n) return false;
    names_remove(tbl, n, at);
    return true;
  }
  if (at == MAX_NAMES) {
    int gone = 0;
    for (; gone < *n; gone++) {
      bool listed = false;
      for (int i = 0; i < nsp && !listed; i++) listed = strcmp(sp[i].uuid, tbl[gone].uuid) == 0;
      if (!listed) break;
    }
    if (gone == *n) return false;
    names_remove(tbl, n, gone);
    at = *n;
  }
  if (at == *n) {
    (*n)++;
    snprintf(tbl[at].uuid, sizeof(tbl[at].uuid), "%s", uuid);
  }
  snprintf(tbl[at].name, sizeof(tbl[at].name), "%s", name);
  return true;
}

static bool sid_set_has(const struct sid_set* set, uint64_t sid) {
  for (int i = 0; i < set->n; i++)
    if (set->sid[i] == sid) return true;
  return false;
}

void sid_set_add(struct sid_set* set, const struct sp* sp, int nsp) {
  int cap = (int)(sizeof(set->sid) / sizeof(set->sid[0]));
  for (int i = 0; i < nsp && set->n < cap; i++)
    if (!sid_set_has(set, sp[i].sid)) set->sid[set->n++] = sp[i].sid;
}

int find_new_space_in(const struct sp* sp, int nsp, const struct sid_set* seen) {
  int found = -1;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].fullscreen || sid_set_has(seen, sp[i].sid)) continue;
    if (sp[i].unsure || found >= 0) return -1;
    found = i;
  }
  return found;
}

bool spaces_sound(const struct sp* sp, int nsp) {
  for (int i = 0; i < nsp; i++) {
    if (sp[i].unsure) return false;
    for (int j = 0; j < i; j++)
      if (sp[j].sid == sp[i].sid || strcmp(sp[j].uuid, sp[i].uuid) == 0) return false;
  }
  return true;
}

bool spaces_same(const struct sp* a, int na, const struct sp* b, int nb) {
  if (na != nb) return false;
  for (int i = 0; i < na; i++)
    if (a[i].sid != b[i].sid || a[i].display != b[i].display || a[i].fullscreen != b[i].fullscreen
        || a[i].unsure != b[i].unsure || strcmp(a[i].uuid, b[i].uuid) != 0) return false;
  return true;
}

int count_workspaces(const struct sp* sp, int nsp, int* mirrors) {
  int d1 = 0;
  *mirrors = 0;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].num > 0) d1++;
    if (sp[i].display == 2 && !sp[i].fullscreen) (*mirrors)++;
  }
  return d1;
}

#define FIRST_SPACE "first"

static int index_of(const struct sp* sp, int nsp, const char* uuid) {
  for (int i = 0; i < nsp; i++)
    if (strcmp(sp[i].uuid, uuid) == 0) return i;
  return -1;
}

int pairs_parse(const char* text, struct space_pair* out, int max) {
  int n = 0;
  while (*text && n < max) {
    size_t len = strcspn(text, "\n");
    char line[128], extra[2];
    if (len < sizeof(line)) {
      memcpy(line, text, len);
      line[len] = '\0';
      struct space_pair* p = &out[n];
      if (sscanf(line, "%39s %39s %1s", p->mirror, p->primary, extra) == 2) {
        if (strcmp(p->mirror, FIRST_SPACE) == 0) p->mirror[0] = '\0';
        if (strcmp(p->primary, FIRST_SPACE) == 0) p->primary[0] = '\0';
        n++;
      }
    }
    text += len;
    if (*text) text++;
  }
  return n;
}

void pairs_append(char* buf, size_t cap, size_t* off, const char* mirror, const char* primary) {
  buf_appendf(buf, cap, off, "%s %s\n", *mirror ? mirror : FIRST_SPACE, *primary ? primary : FIRST_SPACE);
}

bool pairs_swapped(const struct sp* sp, int nsp, const struct space_pair* pairs, int n) {
  bool swapped = false;
  for (int k = 0; k < n; k++) {
    int m = index_of(sp, nsp, pairs[k].mirror), p = index_of(sp, nsp, pairs[k].primary);
    if (m < 0 || p < 0) continue;
    if (sp[m].display == 2 && sp[p].display == 1) return false; // the user moved single spaces
    if (sp[m].display == 1 && sp[p].display == 2) swapped = true;
  }
  return swapped;
}

int orphan_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n) {
  int mirrors, d1 = count_workspaces(sp, nsp, &mirrors);
  if (mirrors <= d1 || mirrors < 2 || !spaces_sound(sp, nsp) || pairs_swapped(sp, nsp, pairs, n)) return -1;
  for (int k = 0; k < n; k++) {
    int m = index_of(sp, nsp, pairs[k].mirror);
    if (m < 0 || sp[m].display != 2 || sp[m].fullscreen || strcmp(pairs[k].primary, "-") == 0) continue;
    if (index_of(sp, nsp, pairs[k].primary) < 0) return m;
  }
  return -1;
}

int recorded_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n, int p) {
  for (int k = 0; k < n; k++) {
    int m = strcmp(pairs[k].primary, sp[p].uuid) == 0 ? index_of(sp, nsp, pairs[k].mirror) : -1;
    if (m >= 0 && sp[m].display == 2 && !sp[m].fullscreen) return m;
  }
  return -1;
}

bool misplaced_mirror(const struct sp* sp, int nsp, const struct space_pair* pairs, int n, int* from, int* to) {
  if (!spaces_sound(sp, nsp)) return false;
  int at = -1;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].num == 0) continue;
    for (int k = 0; k < n; k++) {
      if (strcmp(pairs[k].primary, sp[i].uuid) != 0) continue;
      int m = index_of(sp, nsp, pairs[k].mirror);
      if (m < 0 || sp[m].display != 2) continue;
      // Workspaces are visited in order, so each recorded mirror must come after the one before it.
      if (at >= 0 && sp[m].mc < sp[at].mc) {
        *from = m;
        *to = at;
        return true;
      }
      at = m;
    }
  }
  return false;
}

int pick_destroy_neighbor(const struct sp* sp, int nsp, int p) {
  int left = -1, right = -1;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].num == 0 || i == p) continue;
    if (sp[i].mc < sp[p].mc) {
      if (left < 0 || sp[i].mc > sp[left].mc) left = i;
    } else if (right < 0 || sp[i].mc < sp[right].mc) {
      right = i;
    }
  }
  return left >= 0 ? left : right;
}

static int pick_display_neighbor(const struct sp* sp, int nsp, int idx) {
  int left = -1, right = -1;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].display != sp[idx].display || sp[i].fullscreen || i == idx) continue;
    if (sp[i].mc < sp[idx].mc) {
      if (left < 0 || sp[i].mc > sp[left].mc) left = i;
    } else if (right < 0 || sp[i].mc < sp[right].mc) {
      right = i;
    }
  }
  return left >= 0 ? left : right;
}

struct destroy_plan plan_destroy(const struct sp* sp, int nsp, int p, int mirror) {
  struct destroy_plan plan = {false, -1, -1, -1};
  if (p < 0 || p >= nsp || sp[p].mc <= PINNED || sp[p].fullscreen) return plan;

  int on_p_disp = 0;
  for (int i = 0; i < nsp; i++)
    if (sp[i].display == sp[p].display && !sp[i].fullscreen) on_p_disp++;
  if (on_p_disp < 2) return plan;

  plan.allowed = true;
  if (sp[p].display == 1) {
    plan.d1_target = pick_destroy_neighbor(sp, nsp, p);
    if (plan.d1_target < 0)
      plan.d1_target = pick_display_neighbor(sp, nsp, p);
  } else {
    plan.d1_target = pick_display_neighbor(sp, nsp, p);
  }

  if (sp[p].display == 1 && mirror >= 0 && mirror < nsp) {
    int m = mirror;
    int on_m_disp = 0;
    for (int i = 0; i < nsp; i++)
      if (sp[i].display == sp[m].display && !sp[i].fullscreen) on_m_disp++;
    if (on_m_disp >= 2) {
      plan.mirror = m;
      if (plan.d1_target >= 0 && sp[plan.d1_target].pair >= 0
          && sp[plan.d1_target].pair != m) {
        plan.mirror_target = sp[plan.d1_target].pair;
      } else {
        plan.mirror_target = pick_display_neighbor(sp, nsp, m);
      }
    }
  }
  return plan;
}

enum cli_mode parse_cli_args(int argc, char* const* argv, bool* shadow) {
  if (shadow) *shadow = false;
  if (argc <= 1) return CLI_DAEMON;
  if (strcmp(argv[1], "-m") == 0)
    return argc >= 3 ? CLI_CLIENT : CLI_ERR;
  if (argc == 2 && strcmp(argv[1], "--shadow") == 0) {
    if (shadow) *shadow = true;
    return CLI_DAEMON;
  }
  if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0))
    return CLI_HELP;
  return CLI_ERR;
}

bool command_expires(const char* name) {
  return strcmp(name, "repaint") != 0 && strcmp(name, "status") != 0 && strcmp(name, "version") != 0;
}

bool request_is_stale(uint64_t received_ms, uint64_t last_start_ms, uint64_t stall_start_ms, uint64_t stall_end_ms,
                      uint64_t now_ms) {
  if (received_ms > stall_start_ms + STALE_MS && received_ms < stall_end_ms) return true;
  uint64_t since = received_ms > last_start_ms ? received_ms : last_start_ms;
  return now_ms > since + STALE_MS;
}

struct rect display_usable_rect(struct rect disp, int bar_height) {
  double bh = bar_height > 0 ? (double)bar_height : 0.0;
  double h = disp.h - bh;
  if (h < 0.0) h = 0.0;
  return (struct rect){
    .x = round(disp.x),
    .y = round(disp.y + bh),
    .w = round(disp.w),
    .h = round(h),
  };
}

struct rect fit_rect(struct rect area, struct rect win) {
  struct rect r = win;
  if (r.w > area.w) r.w = area.w;
  if (r.h > area.h) r.h = area.h;
  if (r.x > area.x + area.w - r.w) r.x = area.x + area.w - r.w;
  if (r.y > area.y + area.h - r.h) r.y = area.y + area.h - r.h;
  if (r.x < area.x) r.x = area.x;
  if (r.y < area.y) r.y = area.y;
  return r;
}

struct rect rect_onto_display(struct rect disp, int bar_height, struct rect win) {
  bool off = win.x >= disp.x + disp.w || win.x + win.w <= disp.x || win.y >= disp.y + disp.h || win.y + win.h <= disp.y;
  return off ? fit_rect(display_usable_rect(disp, bar_height), win) : win;
}

struct rect snap_rect(struct rect disp, int bar_height, enum snap_area area) {
  struct rect r = display_usable_rect(disp, bar_height);
  double left_w = floor(r.w / 2.0);
  if (area == SNAP_LEFT) {
    r.w = left_w;
  } else if (area == SNAP_RIGHT) {
    r.x += left_w;
    r.w -= left_w;
  }
  return r;
}

static bool length_reached(double want, double got) {
  return got > want - CELL_SLACK && got < want + CELL_SLACK / 2.0;
}

bool frame_reached(struct rect want, struct rect got) {
  return fabs(got.x - want.x) < 1.0 && fabs(got.y - want.y) < 1.0
      && length_reached(want.w, got.w) && length_reached(want.h, got.h);
}

struct rect center_rect(struct rect disp, int bar_height, double win_w, double win_h) {
  struct rect u = display_usable_rect(disp, bar_height);
  double x = u.x + (u.w - win_w) / 2.0;
  double y = u.y + (u.h - win_h) / 2.0;
  if (x < u.x) x = u.x;
  if (y < u.y) y = u.y;
  return (struct rect){
    .x = round(x),
    .y = round(y),
    .w = round(win_w),
    .h = round(win_h),
  };
}

int theater_find(const struct theater_entry* tbl, int n, const char* uuid) {
  for (int i = 0; i < n; i++)
    if (strcmp(tbl[i].uuid, uuid) == 0) return i;
  return -1;
}

struct theater_entry* theater_add(struct theater_entry* tbl, int* n, int cap, const char* uuid) {
  int idx = theater_find(tbl, *n, uuid);
  if (idx >= 0) return &tbl[idx];
  if (*n >= cap) return NULL;
  struct theater_entry* e = &tbl[(*n)++];
  memset(e, 0, sizeof(*e));
  snprintf(e->uuid, sizeof(e->uuid), "%s", uuid);
  return e;
}

bool theater_remove(struct theater_entry* tbl, int* n, const char* uuid, struct theater_entry* out) {
  int idx = theater_find(tbl, *n, uuid);
  if (idx < 0) return false;
  if (out) *out = tbl[idx];
  for (int i = idx; i + 1 < *n; i++) tbl[i] = tbl[i + 1];
  (*n)--;
  return true;
}

int pin_find(const struct pin_entry* tbl, int n, uint32_t wid) {
  for (int i = 0; i < n; i++)
    if (tbl[i].wid == wid) return i;
  return -1;
}

struct pin_entry* pin_add(struct pin_entry* tbl, int* n, int cap, uint32_t wid) {
  int idx = pin_find(tbl, *n, wid);
  if (idx >= 0) return &tbl[idx];
  if (*n >= cap) return NULL;
  struct pin_entry* e = &tbl[(*n)++];
  memset(e, 0, sizeof(*e));
  e->wid = wid;
  return e;
}

bool pin_remove(struct pin_entry* tbl, int* n, uint32_t wid, struct pin_entry* out) {
  int idx = pin_find(tbl, *n, wid);
  if (idx < 0) return false;
  if (out) *out = tbl[idx];
  for (int i = idx; i + 1 < *n; i++) tbl[i] = tbl[i + 1];
  (*n)--;
  return true;
}

enum theater_bar_mode theater_bar_plan(const struct sp* sp, int nsp, int ndisplays,
                                       const struct theater_entry* tbl, int ntbl,
                                       char* normal_csv, size_t csv_cap) {
  if (normal_csv && csv_cap > 0) normal_csv[0] = '\0';
  if (ntbl <= 0 || ndisplays <= 0) {
    if (normal_csv && csv_cap > 0) snprintf(normal_csv, csv_cap, "all");
    return THEATER_BAR_ALL_NORMAL;
  }
  int n_theater = 0, n_normal = 0;
  size_t off = 0;
  for (int d = 1; d <= ndisplays; d++) {
    int vis = -1;
    for (int i = 0; i < nsp; i++) {
      if (sp[i].display == d && sp[i].visible) { vis = i; break; }
    }
    bool in_theater = (vis >= 0 && theater_find(tbl, ntbl, sp[vis].uuid) >= 0);
    if (in_theater) {
      n_theater++;
    } else {
      if (normal_csv && csv_cap > 0)
        buf_appendf(normal_csv, csv_cap, &off, "%s%d", n_normal > 0 ? "," : "", d);
      n_normal++;
    }
  }
  if (n_theater == 0) {
    if (normal_csv && csv_cap > 0) snprintf(normal_csv, csv_cap, "all");
    return THEATER_BAR_ALL_NORMAL;
  }
  if (n_normal == 0) {
    if (normal_csv && csv_cap > 0) normal_csv[0] = '\0';
    return THEATER_BAR_ALL_THEATER;
  }
  return THEATER_BAR_PARTIAL;
}

static bool wid_in_list(uint32_t wid, const uint32_t* list, int n) {
  for (int i = 0; i < n; i++) if (list[i] == wid) return true;
  return false;
}

bool autofocus_has_front_window(const struct zwin* zlist, int nz, pid_t front_pid,
                                const uint32_t* skip_wids, int nskip) {
  if (front_pid <= 0) return false;
  for (int i = 0; i < nz; i++) {
    if (wid_in_list(zlist[i].wid, skip_wids, nskip)) continue;
    if (zlist[i].is_front || zlist[i].pid == front_pid) return true;
  }
  return false;
}

int autofocus_pick_candidates(const struct zwin* zlist, int nz,
                              pid_t front_pid, pid_t self_pid,
                              const uint32_t* skip_wids, int nskip,
                              struct zwin* out, int cap) {
  int n = 0;
  for (int i = 0; i < nz && n < cap; i++) {
    if (zlist[i].wid == 0 || zlist[i].pid <= 0) continue;
    if (wid_in_list(zlist[i].wid, skip_wids, nskip)) continue;
    if (zlist[i].pid == self_pid || zlist[i].pid == front_pid || zlist[i].is_front)
      continue;
    out[n++] = zlist[i];
  }
  return n;
}

void autofocus_on_space_sync(struct autofocus_state* st, uint64_t active_sid,
                             pid_t front_pid, bool has_window) {
  st->pending = false;
  st->pending_seq++;
  st->active_sid = active_sid;
  st->front_pid = front_pid;
  st->had_window = (front_pid > 0 && has_window);
}

void autofocus_on_app_activated(struct autofocus_state* st, uint64_t active_sid,
                                pid_t front_pid, bool has_window) {
  st->pending = false;
  st->pending_seq++;
  st->terminating_pid = 0;
  st->active_sid = active_sid;
  st->front_pid = front_pid;
  st->had_window = (front_pid > 0 && has_window);
}

void autofocus_on_app_terminated(struct autofocus_state* st, pid_t pid) {
  if (pid <= 0) return;
  st->terminating_pid = pid;
  if (pid == st->front_pid || pid == st->pending_pid) {
    st->pending = false;
    st->pending_seq++;
    st->had_window = false;
  }
}

void autofocus_on_app_hidden(struct autofocus_state* st, pid_t pid) {
  if (pid <= 0) return;
  if (pid == st->front_pid || pid == st->pending_pid) {
    st->pending = false;
    st->pending_seq++;
    st->had_window = false;
  }
}

bool autofocus_on_window_event(struct autofocus_state* st,
                               uint64_t active_sid, pid_t front_pid, pid_t self_pid,
                               bool app_alive, bool busy, bool has_window,
                               uint64_t gen, uint64_t app_gen, uint64_t* out_seq) {
  if (busy || !app_alive || front_pid <= 0 || front_pid == self_pid
      || front_pid == st->terminating_pid) {
    st->pending = false;
    st->pending_seq++;
    if (!app_alive || front_pid <= 0 || front_pid == self_pid
        || front_pid == st->terminating_pid)
      st->had_window = false;
    return false;
  }
  // Space or front app changed before its observer/sync ran: re-baseline instead of firing.
  if (active_sid != st->active_sid || front_pid != st->front_pid) {
    st->pending = false;
    st->pending_seq++;
    st->active_sid = active_sid;
    st->front_pid = front_pid;
    st->had_window = has_window;
    return false;
  }
  if (has_window) {
    st->had_window = true;
    if (st->pending) {
      st->pending = false;
      st->pending_seq++;
    }
    return false;
  }
  if (!st->had_window) return false;
  if (st->pending && st->pending_sid == active_sid && st->pending_pid == front_pid
      && st->pending_gen == gen && st->pending_app_gen == app_gen)
    return false;

  st->pending = true;
  st->pending_seq++;
  st->pending_sid = active_sid;
  st->pending_pid = front_pid;
  st->pending_gen = gen;
  st->pending_app_gen = app_gen;
  if (out_seq) *out_seq = st->pending_seq;
  return true;
}

bool autofocus_should_focus_on_settle(struct autofocus_state* st, uint64_t seq,
                                      uint64_t active_sid, pid_t front_pid, pid_t self_pid,
                                      bool app_alive, bool busy, bool has_window,
                                      uint64_t gen, uint64_t app_gen) {
  if (!st->pending || seq != st->pending_seq) return false;
  st->pending = false;
  if (busy || !app_alive) return false;
  if (front_pid <= 0 || front_pid == self_pid || front_pid == st->terminating_pid) {
    st->had_window = false;
    return false;
  }
  if (active_sid != st->pending_sid || front_pid != st->pending_pid) {
    st->active_sid = active_sid;
    st->front_pid = front_pid;
    st->had_window = has_window;
    return false;
  }
  if (gen != st->pending_gen || app_gen != st->pending_app_gen) {
    st->had_window = has_window;
    return false;
  }
  if (has_window) {
    st->had_window = true;
    return false;
  }
  st->had_window = false;
  return true;
}
