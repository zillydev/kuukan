#include "config.h"
#define JSMN_STATIC
#include "../vendor/jsmn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CFG_MAX_FILE (1 << 18)
#define CFG_MAX_TOK 4096

static int tok_eq(const char* js, const jsmntok_t* t, const char* s) {
  int n = t->end - t->start;
  return t->type == JSMN_STRING && n >= 0 && (int)strlen(s) == n
         && strncmp(js + t->start, s, (size_t)n) == 0;
}

static bool tok_prim_eq(const char* js, const jsmntok_t* t, const char* s) {
  int n = t->end - t->start;
  return t->type == JSMN_PRIMITIVE && n >= 0 && (int)strlen(s) == n
         && strncmp(js + t->start, s, (size_t)n) == 0;
}

static int tok_skip(const jsmntok_t* t, int ntok, int i) {
  if (i < 0 || i >= ntok) return ntok;
  int need = 1;
  while (need > 0 && i < ntok) {
    need += t[i].size - 1;
    i++;
  }
  return i;
}

static void tok_copy(const char* js, const jsmntok_t* t, char* out, size_t cap) {
  if (cap == 0) return;
  int n = t->end - t->start;
  if (n < 0) n = 0;
  size_t len = (size_t)n;
  if (len >= cap) len = cap - 1;
  memcpy(out, js + t->start, len);
  out[len] = '\0';
}

static void expand_home(const char* in, const char* home, char* out, size_t cap) {
  if (in[0] == '~' && (in[1] == '/' || in[1] == '\0') && home && *home)
    snprintf(out, cap, "%s%s", home, in + 1);
  else
    snprintf(out, cap, "%s", in);
}

void config_init_defaults(struct kuukan_config* cfg, const char* home) {
  memset(cfg, 0, sizeof(*cfg));
  static const struct { const char* app; const char* item; } defs[3] = {
    {"Slack", "app.Slack"}, {"Discord", "app.Discord"}, {"Beeper Desktop", "app.Beeper"},
  };
  cfg->npapps = 3;
  for (int i = 0; i < 3; i++) {
    snprintf(cfg->papps[i].app, sizeof(cfg->papps[i].app), "%s", defs[i].app);
    snprintf(cfg->papps[i].item, sizeof(cfg->papps[i].item), "%s", defs[i].item);
  }
  if (home && *home)
    snprintf(cfg->ccm_path, sizeof(cfg->ccm_path),
             "%s/.config/claude-code-manager/session-status.json", home);
  cfg->colors = color_palette_default();
  cfg->bar_height = 39;
  cfg->w_battery = true;
  cfg->w_volume = true;
  cfg->w_cpu_ram = true;
  cfg->w_theme = true;
  cfg->w_okiro = true;
  cfg->w_media = true;
  static const char* const def_todos[2] = {"todo.personal", "todo.work"};
  cfg->ntodos = 2;
  for (int i = 0; i < 2; i++)
    snprintf(cfg->todos[i], sizeof(cfg->todos[i]), "%s", def_todos[i]);
}

static void parse_colors(struct color_palette* pal, const char* js,
                         const jsmntok_t* tok, int ntok, int obj) {
  int i = obj + 1;
  for (int k = 0; k < tok[obj].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (tok[val].type != JSMN_STRING || tok[val].end <= tok[val].start) continue;
    char* dst = NULL;
    if (tok_eq(js, &tok[key], "mauve"))          dst = pal->sel_bg;
    else if (tok_eq(js, &tok[key], "base"))      dst = pal->sel_fg;
    else if (tok_eq(js, &tok[key], "surface0"))  dst = pal->rest_bg;
    else if (tok_eq(js, &tok[key], "peach"))     dst = pal->papp_badge;
    else if (tok_eq(js, &tok[key], "yellow"))    dst = pal->waiting;
    else if (tok_eq(js, &tok[key], "blue"))      dst = pal->unread;
    else if (tok_eq(js, &tok[key], "green"))     dst = pal->running;
    else if (tok_eq(js, &tok[key], "teal"))      dst = pal->background;
    else if (tok_eq(js, &tok[key], "text"))      dst = pal->def;
    else if (tok_eq(js, &tok[key], "subtext"))   dst = pal->subtext;
    if (dst) tok_copy(js, &tok[val], dst, COLOR_STR_MAX);
  }
}

static void parse_bar(struct kuukan_config* cfg, const char* js,
                      const jsmntok_t* tok, int ntok, int obj) {
  int i = obj + 1;
  for (int k = 0; k < tok[obj].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (tok_eq(js, &tok[key], "colors") && tok[val].type == JSMN_OBJECT) {
      parse_colors(&cfg->colors, js, tok, ntok, val);
    } else if (tok_eq(js, &tok[key], "height") && tok[val].type == JSMN_PRIMITIVE) {
      double h = strtod(js + tok[val].start, NULL);
      if (h > 0 && h < 500 && h == (int)h) cfg->bar_height = (int)h;
    }
  }
}

static void parse_widget_enabled(bool* dst, const char* js,
                                 const jsmntok_t* tok, int ntok, int obj) {
  int i = obj + 1;
  for (int k = 0; k < tok[obj].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (tok_eq(js, &tok[key], "enabled"))
      *dst = !tok_prim_eq(js, &tok[val], "false");
  }
}

static const char* json_space(const char* s) { return s + strspn(s, " \t\r\n"); }

static const char* json_string(const char* s) {
  if (*s++ != '"') return NULL;
  for (; *s != '"'; s++) {
    if ((unsigned char)*s < 0x20) return NULL;
    if (*s == '\\' && !strchr("\"\\/bfnrtu", *++s)) return NULL;
    if (!*s) return NULL;
  }
  return s + 1;
}

// The end of the JSON value at s, or NULL. jsmn takes a file with a stray comma that jq, and so the bar and yabai, reject.
static const char* json_value(const char* s, int depth) {
  s = json_space(s);
  if (*s == '"') return json_string(s);
  if (*s != '{' && *s != '[') {
    size_t n = strcspn(s, " \t\r\n,]}");
    if ((n == 4 && (!strncmp(s, "true", 4) || !strncmp(s, "null", 4))) || (n == 5 && !strncmp(s, "false", 5))) return s + n;
    char* end;
    if (n == 0 || strspn(s, "0123456789+-.eE") < n) return NULL;
    strtod(s, &end);
    return end == s + n ? end : NULL;
  }
  char close = *s == '{' ? '}' : ']';
  if (depth > 32) return NULL;
  const char* next = json_space(s + 1);
  if (*next == close) return next + 1;
  for (;;) {
    if (close == '}') {
      next = json_string(json_space(next));
      if (!next || *(next = json_space(next)) != ':') return NULL;
      next++;
    }
    next = json_value(next, depth + 1);
    if (!next) return NULL;
    next = json_space(next);
    if (*next == close) return next + 1;
    if (*next++ != ',') return NULL;
  }
}

static bool json_valid(const char* s) {
  const char* end = json_value(s, 0);
  return end && !*json_space(end);
}

static void parse_todos(struct kuukan_config* cfg, const char* js,
                        const jsmntok_t* tok, int ntok, int arr) {
  cfg->ntodos = 0;
  int i = arr + 1;
  for (int a = 0; a < tok[arr].size && i < ntok; a++) {
    int elem = i;
    i = tok_skip(tok, ntok, elem);
    if (tok[elem].type != JSMN_OBJECT || cfg->ntodos >= MAX_TODOS) continue;
    char id[64] = "", file[64] = "";
    int fi = elem + 1;
    for (int f = 0; f < tok[elem].size && fi + 1 < ntok; f++) {
      int fkey = fi, fval = fi + 1;
      fi = tok_skip(tok, ntok, fval);
      if (tok_eq(js, &tok[fkey], "id") && tok[fval].type == JSMN_STRING)
        tok_copy(js, &tok[fval], id, sizeof(id));
      else if (tok_eq(js, &tok[fkey], "file") && tok[fval].type == JSMN_STRING)
        tok_copy(js, &tok[fval], file, sizeof(file));
    }
    if (id[0] && file[0]) {
      snprintf(cfg->todos[cfg->ntodos], sizeof(cfg->todos[cfg->ntodos]), "%s", id);
      cfg->ntodos++;
    }
  }
}

static void parse_widgets(struct kuukan_config* cfg, const char* js,
                          const jsmntok_t* tok, int ntok, int obj) {
  int i = obj + 1;
  for (int k = 0; k < tok[obj].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (tok_eq(js, &tok[key], "battery") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_battery, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "volume") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_volume, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "cpu_ram") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_cpu_ram, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "theme") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_theme, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "okiro") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_okiro, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "media") && tok[val].type == JSMN_OBJECT)
      parse_widget_enabled(&cfg->w_media, js, tok, ntok, val);
    else if (tok_eq(js, &tok[key], "todos") && tok[val].type == JSMN_ARRAY)
      parse_todos(cfg, js, tok, ntok, val);
  }
}

static void parse_pinned_apps(struct kuukan_config* cfg, const char* js,
                              const jsmntok_t* tok, int ntok, int arr) {
  cfg->npapps = 0;
  int i = arr + 1;
  for (int a = 0; a < tok[arr].size && i < ntok; a++) {
    int elem = i;
    i = tok_skip(tok, ntok, elem);
    if (tok[elem].type != JSMN_OBJECT || cfg->npapps >= MAX_PAPPS) continue;
    char id[56] = "", app[64] = "";
    bool bar = false;
    int fi = elem + 1;
    for (int f = 0; f < tok[elem].size && fi + 1 < ntok; f++) {
      int fkey = fi, fval = fi + 1;
      fi = tok_skip(tok, ntok, fval);
      if (tok_eq(js, &tok[fkey], "id") && tok[fval].type == JSMN_STRING)
        tok_copy(js, &tok[fval], id, sizeof(id));
      else if (tok_eq(js, &tok[fkey], "app") && tok[fval].type == JSMN_STRING)
        tok_copy(js, &tok[fval], app, sizeof(app));
      else if (tok_eq(js, &tok[fkey], "bar"))
        bar = tok_prim_eq(js, &tok[fval], "true");
    }
    if (bar && id[0] && app[0]) {
      snprintf(cfg->papps[cfg->npapps].app, sizeof(cfg->papps[cfg->npapps].app), "%s", app);
      snprintf(cfg->papps[cfg->npapps].item, sizeof(cfg->papps[cfg->npapps].item), "app.%s", id);
      cfg->npapps++;
    }
  }
}

bool config_apply_file(struct kuukan_config* cfg, const char* path, const char* home) {
  if (!path || !*path) return false;
  FILE* f = fopen(path, "r");
  if (!f) return false;
  struct stat st;
  size_t cap = CFG_MAX_FILE;
  if (fstat(fileno(f), &st) == 0 && st.st_size >= 0) {
    size_t sz = (size_t)st.st_size;
    cap = (sz < CFG_MAX_FILE - 1) ? sz + 1 : CFG_MAX_FILE;
  }
  char* js = malloc(cap);
  if (!js) { fclose(f); return false; }
  size_t len = fread(js, 1, cap - 1, f);
  fclose(f);
  js[len] = '\0';
  if (len >= 3 && memcmp(js, "\xef\xbb\xbf", 3) == 0) memset(js, ' ', 3); // a byte order mark, which jq skips too
  if (!json_valid(js)) {
    fprintf(stderr, "config: %s is not a valid config, so its settings are not used\n", path);
    free(js);
    return false;
  }

  jsmntok_t* tok = malloc(CFG_MAX_TOK * sizeof(jsmntok_t));
  if (!tok) { free(js); return false; }
  jsmn_parser p;
  jsmn_init(&p);
  int ntok = jsmn_parse(&p, js, len, tok, CFG_MAX_TOK);
  if (ntok < 1 || tok[0].type != JSMN_OBJECT) {
    free(tok);
    free(js);
    return false;
  }

  int i = 1;
  for (int k = 0; k < tok[0].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (tok_eq(js, &tok[key], "pinned_apps") && tok[val].type == JSMN_ARRAY) {
      parse_pinned_apps(cfg, js, tok, ntok, val);
    } else if (tok_eq(js, &tok[key], "bar") && tok[val].type == JSMN_OBJECT) {
      parse_bar(cfg, js, tok, ntok, val);
    } else if (tok_eq(js, &tok[key], "widgets") && tok[val].type == JSMN_OBJECT) {
      parse_widgets(cfg, js, tok, ntok, val);
    } else if (tok_eq(js, &tok[key], "session_status_file")) {
      if (tok[val].type == JSMN_STRING) {
        char raw[512];
        tok_copy(js, &tok[val], raw, sizeof(raw));
        if (raw[0]) expand_home(raw, home, cfg->ccm_path, sizeof(cfg->ccm_path));
        else cfg->ccm_path[0] = '\0';
      } else if (tok_prim_eq(js, &tok[val], "null")) {
        cfg->ccm_path[0] = '\0';
      }
    }
  }
  free(tok);
  free(js);
  return true;
}

void config_load(struct kuukan_config* cfg, const char* home) {
  config_init_defaults(cfg, home);
  char path[512];
  if (home && *home) {
    snprintf(path, sizeof(path), "%s/.config/kuukan/config.default.json", home);
    config_apply_file(cfg, path, home);
  }
  const char* env = getenv("KUUKAN_CONFIG");
  if (env && *env) {
    config_apply_file(cfg, env, home);
  } else if (home && *home) {
    snprintf(path, sizeof(path), "%s/.config/kuukan/config.json", home);
    config_apply_file(cfg, path, home);
  }
}
