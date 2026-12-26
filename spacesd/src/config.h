// config.h — JSON configuration loader for spacesd (pinned apps, palette, session status).
#pragma once
#include "colors.h"
#include <stdbool.h>

#define MAX_PAPPS 16
#define MAX_TODOS 16

struct papp_cfg {
  char app[64];
  char item[64];
};

struct kuukan_config {
  struct papp_cfg papps[MAX_PAPPS];
  int npapps;
  char ccm_path[512];
  struct color_palette colors;
  int bar_height;
  bool w_battery;
  bool w_volume;
  bool w_cpu_ram;
  bool w_theme;
  bool w_okiro;
  bool w_media;
  char todos[MAX_TODOS][64];
  int ntodos;
};

void config_init_defaults(struct kuukan_config* cfg, const char* home);
bool config_apply_file(struct kuukan_config* cfg, const char* path, const char* home);
void config_load(struct kuukan_config* cfg, const char* home);
