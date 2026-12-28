// colors.h — space and pinned-app palette plus the visible/session-status colour policy.
#pragma once
#include <stddef.h>
#include <stdbool.h>

#define COLOR_STR_MAX 16

#define COL_SEL_BG      "0xffcba6f7"
#define COL_SEL_FG      "0xff1e1e2e"
#define COL_REST_BG     "0xff313244"
#define COL_PAPP_BADGE  "0xfffab387"
#define COL_WAITING     "0xfff9e2af"
#define COL_UNREAD      "0xff89b4fa"
#define COL_RUNNING     "0xffa6e3a1"
#define COL_BACKGROUND  "0xff94e2d5"
#define COL_DEFAULT     "0xffcdd6f4"
#define COL_SUBTEXT     "0xffa6adc8"

struct color_palette {
  char sel_bg[COLOR_STR_MAX];
  char sel_fg[COLOR_STR_MAX];
  char rest_bg[COLOR_STR_MAX];
  char papp_badge[COLOR_STR_MAX];
  char waiting[COLOR_STR_MAX];
  char unread[COLOR_STR_MAX];
  char running[COLOR_STR_MAX];
  char background[COLOR_STR_MAX];
  char def[COLOR_STR_MAX];
  char subtext[COLOR_STR_MAX];
};

static inline struct color_palette color_palette_default(void) {
  struct color_palette p = {
    .sel_bg     = COL_SEL_BG,
    .sel_fg     = COL_SEL_FG,
    .rest_bg    = COL_REST_BG,
    .papp_badge = COL_PAPP_BADGE,
    .waiting    = COL_WAITING,
    .unread     = COL_UNREAD,
    .running    = COL_RUNNING,
    .background = COL_BACKGROUND,
    .def        = COL_DEFAULT,
    .subtext    = COL_SUBTEXT,
  };
  return p;
}

// Selected spaces fill with the winning status colour (text stays dark base for contrast);
// unselected spaces tint text on surface0. Priority: waiting > unread > running > background.
static inline void space_colors_pal(const struct color_palette* pal,
                                    bool visible, int wa, int un, int ru, int bg_cnt,
                                    const char** bg, const char** fg) {
  const char* accent = wa > 0 ? pal->waiting
                     : un > 0 ? pal->unread
                     : ru > 0 ? pal->running
                     : bg_cnt > 0 ? pal->background
                     : NULL;
  if (visible) {
    *bg = accent ? accent : pal->sel_bg;
    *fg = pal->sel_fg;
  } else {
    *bg = pal->rest_bg;
    *fg = accent ? accent : pal->def;
  }
}

static inline void space_colors(bool visible, int wa, int un, int ru, int bg_cnt,
                                const char** bg, const char** fg) {
  const char* accent = wa > 0 ? COL_WAITING
                     : un > 0 ? COL_UNREAD
                     : ru > 0 ? COL_RUNNING
                     : bg_cnt > 0 ? COL_BACKGROUND
                     : NULL;
  if (visible) {
    *bg = accent ? accent : COL_SEL_BG;
    *fg = COL_SEL_FG;
  } else {
    *bg = COL_REST_BG;
    *fg = accent ? accent : COL_DEFAULT;
  }
}
