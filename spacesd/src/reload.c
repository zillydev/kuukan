// reload.c — see reload.h.
#include "reload.h"
#include "ccm.h"
#include "render.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool ccm_has_unknown_window(void) {
  for (int c = 0; c < g_nccm; c++) {
    bool found = false;
    for (int w = 0; w < g_nwin; w++) {
      if (g_win[w].wid == g_ccm[c].wid) { found = true; break; }
    }
    if (!found) return true;
  }
  return false;
}

static void on_ccm_changed(void) {
  g_nccm = ccm_load(g_ccm_path, g_ccm, MAX_CCM);
  if (ccm_has_unknown_window()) rebuild_windows();
  logln("ccm: reload n=%d", g_nccm);
  render(false);
}

void config_reload(void) {
  config_load(&g_cfg, getenv("HOME"));
  if (strcmp(g_ccm_path, g_cfg.ccm_path) == 0) return;
  snprintf(g_ccm_path, sizeof(g_ccm_path), "%s", g_cfg.ccm_path);
  if (g_ccm_path[0]) ccm_watch(g_ccm_path, on_ccm_changed);
  else ccm_unwatch();
}
