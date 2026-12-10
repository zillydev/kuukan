#include "model.h"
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
