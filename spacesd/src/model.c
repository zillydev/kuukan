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
  for (int i = 0; i < nsp; i++) sp[i].pair = -1;
  if (ndisplays < 2) return;
  int d1[MAX_SPACES], d2[MAX_SPACES], n1 = 0, n2 = 0;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].display == 1 && sp[i].mc > PINNED) d1[n1++] = i;
    if (sp[i].display == 2) d2[n2++] = i;
  }
  for (int i = 0; i < n1 && i < n2; i++) {
    sp[d1[i]].pair = d2[i];
    sp[d2[i]].pair = d1[i];
  }
}

int find_new_space_in(const struct sp* sp, int nsp, char snapshot[][40], int snap_n) {
  for (int i = 0; i < nsp; i++) {
    bool known = false;
    for (int j = 0; j < snap_n; j++) {
      if (strcmp(sp[i].uuid, snapshot[j]) == 0) {
        known = true;
        break;
      }
    }
    if (!known) return i;
  }
  return -1;
}

int pick_destroy_neighbor(const struct sp* sp, int nsp, int p) {
  int left = -1, right = -1;
  for (int i = 0; i < nsp; i++) {
    if (sp[i].display != 1 || sp[i].mc <= PINNED || i == p) continue;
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
    if (sp[i].display != sp[idx].display || i == idx) continue;
    if (sp[i].mc < sp[idx].mc) {
      if (left < 0 || sp[i].mc > sp[left].mc) left = i;
    } else if (right < 0 || sp[i].mc < sp[right].mc) {
      right = i;
    }
  }
  return left >= 0 ? left : right;
}

struct destroy_plan plan_destroy(const struct sp* sp, int nsp, int p) {
  struct destroy_plan plan = {false, -1, -1, -1};
  if (p < 0 || p >= nsp || sp[p].mc <= PINNED) return plan;

  int on_p_disp = 0;
  for (int i = 0; i < nsp; i++)
    if (sp[i].display == sp[p].display) on_p_disp++;
  if (on_p_disp < 2) return plan;

  plan.allowed = true;
  if (sp[p].display == 1) {
    plan.d1_target = pick_destroy_neighbor(sp, nsp, p);
    if (plan.d1_target < 0)
      plan.d1_target = pick_display_neighbor(sp, nsp, p);
  } else {
    plan.d1_target = pick_display_neighbor(sp, nsp, p);
  }

  if (sp[p].display == 1 && sp[p].pair >= 0 && sp[p].pair < nsp) {
    int m = sp[p].pair;
    int on_m_disp = 0;
    for (int i = 0; i < nsp; i++)
      if (sp[i].display == sp[m].display) on_m_disp++;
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

struct rect theater_usable_rect(struct rect disp, int bar_height) {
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

struct rect theater_center_rect(struct rect disp, int bar_height, double win_w, double win_h) {
  struct rect u = theater_usable_rect(disp, bar_height);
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
  if (!uuid || !*uuid) return -1;
  for (int i = 0; i < n; i++)
    if (strcmp(tbl[i].uuid, uuid) == 0) return i;
  return -1;
}

struct theater_entry* theater_add(struct theater_entry* tbl, int* n, int cap, const char* uuid) {
  if (!uuid || !*uuid) return NULL;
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
