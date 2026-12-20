#include "ccm.h"
#define JSMN_STATIC
#include "../vendor/jsmn.h"
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CCM_MAX_FILE (1 << 20)
#define CCM_MAX_TOK 8192

static int tok_eq(const char* js, const jsmntok_t* t, const char* s) {
  int n = t->end - t->start;
  return t->type == JSMN_STRING && n >= 0 && (int)strlen(s) == n
         && strncmp(js + t->start, s, (size_t)n) == 0;
}

static int tok_prim_eq(const char* js, const jsmntok_t* t, const char* s) {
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

int ccm_load(const char* path, struct ccm_session* out, int max) {
  if (!path || !*path) return 0;
  int count = 0;
  FILE* f = fopen(path, "r");
  if (!f) return 0;
  struct stat st;
  size_t cap = CCM_MAX_FILE;
  if (fstat(fileno(f), &st) == 0 && st.st_size >= 0) {
    size_t sz = (size_t)st.st_size;
    cap = (sz < CCM_MAX_FILE - 1) ? sz + 1 : CCM_MAX_FILE;
  }
  char* js = malloc(cap);
  if (!js) { fclose(f); return 0; }
  size_t len = fread(js, 1, cap - 1, f);
  fclose(f);
  js[len] = '\0';

  jsmntok_t* tok = malloc(CCM_MAX_TOK * sizeof(jsmntok_t));
  if (!tok) { free(js); return 0; }
  jsmn_parser p;
  jsmn_init(&p);
  int ntok = jsmn_parse(&p, js, len, tok, CCM_MAX_TOK);
  if (ntok < 1 || tok[0].type != JSMN_OBJECT) {
    free(tok);
    free(js);
    return 0;
  }

  int i = 1;
  for (int k = 0; k < tok[0].size && i + 1 < ntok; k++) {
    int key = i, val = i + 1;
    i = tok_skip(tok, ntok, val);
    if (!tok_eq(js, &tok[key], "sessions") || tok[val].type != JSMN_OBJECT)
      continue;
    int si = val + 1;
    for (int s = 0; s < tok[val].size && si + 1 < ntok; s++) {
      int sval = si + 1;
      si = tok_skip(tok, ntok, sval);
      if (tok[sval].type != JSMN_OBJECT) continue;
      long wid = -1;
      int waiting = 0, unread = 0, running = 0, background = 0;
      int fi = sval + 1;
      for (int fnum = 0; fnum < tok[sval].size && fi + 1 < ntok; fnum++) {
        int fkey = fi, fval = fi + 1;
        fi = tok_skip(tok, ntok, fval);
        if (tok_eq(js, &tok[fkey], "window")
            && tok[fval].type == JSMN_PRIMITIVE) {
          wid = strtol(js + tok[fval].start, NULL, 10);
        } else if (tok_eq(js, &tok[fkey], "state")
                   && tok[fval].type == JSMN_STRING) {
          waiting = tok_eq(js, &tok[fval], "waiting");
          unread = tok_eq(js, &tok[fval], "unread");
          running = tok_eq(js, &tok[fval], "running");
          if (tok_eq(js, &tok[fval], "background")) background = 1;
        } else if (tok_eq(js, &tok[fkey], "background")
                   && tok_prim_eq(js, &tok[fval], "true")) {
          background = 1;
        }
      }
      if (wid > 0 && (waiting || unread || running || background) && count < max) {
        out[count].wid = (uint32_t)wid;
        out[count].waiting = waiting;
        out[count].unread = unread;
        out[count].running = running;
        out[count].background = background;
        count++;
      }
    }
  }
  free(tok);
  free(js);
  return count;
}

struct ccm_stat_sig {
  bool exists;
  dev_t dev;
  ino_t ino;
  off_t size;
  time_t mtime_sec;
  long mtime_nsec;
};

static char* g_path = NULL;
static char* g_dir = NULL;
static dispatch_queue_t g_queue = NULL;
static void (*g_changed)(void) = NULL;
static dispatch_source_t g_dir_src = NULL;
static dev_t g_dir_dev = 0;
static ino_t g_dir_ino = 0;
static dispatch_source_t g_file_src = NULL;
static dev_t g_file_dev = 0;
static ino_t g_file_ino = 0;
static struct ccm_stat_sig g_last_sig = {0};
static bool g_debounce = false;
static bool g_force_reload = false;
static int g_retry_ms = 200;
static bool g_retry_scheduled = false;
static uint64_t g_watch_gen = 0;

static void ccm_check(bool force);
static void ccm_schedule_check(bool force);

static void ccm_sig_read(const char* path, struct ccm_stat_sig* out) {
  struct stat st;
  if (path && stat(path, &st) == 0) {
    out->exists = true;
    out->dev = st.st_dev;
    out->ino = st.st_ino;
    out->size = st.st_size;
    out->mtime_sec = st.st_mtimespec.tv_sec;
    out->mtime_nsec = st.st_mtimespec.tv_nsec;
  } else {
    memset(out, 0, sizeof(*out));
  }
}

static bool ccm_sig_eq(const struct ccm_stat_sig* a, const struct ccm_stat_sig* b) {
  if (a->exists != b->exists) return false;
  if (!a->exists) return true;
  return a->dev == b->dev && a->ino == b->ino && a->size == b->size
         && a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec;
}

static void cancel_src(dispatch_source_t* src) {
  if (*src) {
    dispatch_source_cancel(*src);
    *src = NULL;
  }
}

static void schedule_dir_retry(void) {
  if (g_retry_scheduled || !g_queue) return;
  g_retry_scheduled = true;
  int delay = g_retry_ms;
  g_retry_ms = (g_retry_ms < 1000) ? g_retry_ms * 2 : 1000;
  uint64_t gen = g_watch_gen;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)delay * NSEC_PER_MSEC),
                 g_queue, ^{
                   if (gen != g_watch_gen) return;
                   g_retry_scheduled = false;
                   ccm_check(false);
                 });
}

// Keep the parent directory permanently watched so atomic rename(tmp, path) always wakes
// without losing track across inode swaps.
static void arm_dir_if_needed(void) {
  if (!g_dir || !g_queue) return;
  struct stat st;
  if (stat(g_dir, &st) != 0) {
    cancel_src(&g_dir_src);
    g_dir_dev = 0;
    g_dir_ino = 0;
    schedule_dir_retry();
    return;
  }
  if (g_dir_src && g_dir_dev == st.st_dev && g_dir_ino == st.st_ino) return;

  cancel_src(&g_dir_src);
  int fd = open(g_dir, O_EVTONLY);
  if (fd < 0) {
    g_dir_dev = 0;
    g_dir_ino = 0;
    schedule_dir_retry();
    return;
  }
  struct stat fst;
  if (fstat(fd, &fst) != 0) {
    close(fd);
    schedule_dir_retry();
    return;
  }
  g_dir_dev = fst.st_dev;
  g_dir_ino = fst.st_ino;
  g_retry_ms = 200;
  uint64_t gen = g_watch_gen;
  unsigned long mask = DISPATCH_VNODE_WRITE | DISPATCH_VNODE_DELETE | DISPATCH_VNODE_RENAME;
  g_dir_src = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, mask, g_queue);
  dispatch_source_set_event_handler(g_dir_src, ^{
    if (gen != g_watch_gen) return;
    ccm_schedule_check(false);
  });
  dispatch_source_set_cancel_handler(g_dir_src, ^{ close(fd); });
  dispatch_resume(g_dir_src);

  struct stat after;
  if (stat(g_dir, &after) != 0 || after.st_dev != g_dir_dev || after.st_ino != g_dir_ino)
    ccm_schedule_check(false);
}

// Also watch the target file itself to catch in-place writes that do not touch the directory.
static void arm_file_if_needed(const struct ccm_stat_sig* cur) {
  if (!g_path || !g_queue) return;
  if (!cur->exists) {
    cancel_src(&g_file_src);
    g_file_dev = 0;
    g_file_ino = 0;
    return;
  }
  if (g_file_src && g_file_dev == cur->dev && g_file_ino == cur->ino) return;

  cancel_src(&g_file_src);
  int fd = open(g_path, O_EVTONLY);
  if (fd < 0) {
    g_file_dev = 0;
    g_file_ino = 0;
    return;
  }
  struct stat fst;
  if (fstat(fd, &fst) != 0) {
    close(fd);
    g_file_dev = 0;
    g_file_ino = 0;
    return;
  }
  g_file_dev = fst.st_dev;
  g_file_ino = fst.st_ino;
  uint64_t gen = g_watch_gen;
  unsigned long mask = DISPATCH_VNODE_WRITE | DISPATCH_VNODE_DELETE
                       | DISPATCH_VNODE_RENAME | DISPATCH_VNODE_EXTEND;
  g_file_src = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, mask, g_queue);
  dispatch_source_set_event_handler(g_file_src, ^{
    if (gen != g_watch_gen) return;
    ccm_schedule_check(true);
  });
  dispatch_source_set_cancel_handler(g_file_src, ^{ close(fd); });
  dispatch_resume(g_file_src);

  // Close the open-to-resume race: if path swapped while arming, recheck immediately.
  struct ccm_stat_sig after;
  ccm_sig_read(g_path, &after);
  if (!after.exists || after.dev != g_file_dev || after.ino != g_file_ino)
    ccm_schedule_check(false);
}

static void ccm_schedule_check(bool force) {
  if (force) g_force_reload = true;
  if (g_debounce || !g_queue) return;
  g_debounce = true;
  uint64_t gen = g_watch_gen;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_MSEC),
                 g_queue, ^{
                   if (gen != g_watch_gen) return;
                   g_debounce = false;
                   bool forced = g_force_reload;
                   g_force_reload = false;
                   ccm_check(forced);
                 });
}

static void ccm_check(bool force) {
  if (!g_path) return;
  arm_dir_if_needed();
  struct ccm_stat_sig cur;
  ccm_sig_read(g_path, &cur);
  arm_file_if_needed(&cur);
  if (force || !ccm_sig_eq(&cur, &g_last_sig)) {
    g_last_sig = cur;
    if (g_changed) g_changed();
  }
}

void ccm_poll(void) {
  ccm_check(false);
}

void ccm_sync(void) {
  if (!g_path) return;
  arm_dir_if_needed();
  ccm_sig_read(g_path, &g_last_sig);
  arm_file_if_needed(&g_last_sig);
}

void ccm_unwatch(void) {
  g_watch_gen++;
  cancel_src(&g_dir_src);
  cancel_src(&g_file_src);
  free(g_path);
  free(g_dir);
  g_path = NULL;
  g_dir = NULL;
  g_queue = NULL;
  g_changed = NULL;
  g_dir_dev = 0;
  g_dir_ino = 0;
  g_file_dev = 0;
  g_file_ino = 0;
  memset(&g_last_sig, 0, sizeof(g_last_sig));
  g_debounce = false;
  g_force_reload = false;
  g_retry_ms = 200;
  g_retry_scheduled = false;
}

void ccm_watch_on(const char* path, dispatch_queue_t queue, void (*changed)(void)) {
  ccm_unwatch();
  g_path = strdup(path);
  const char* slash = strrchr(path, '/');
  if (slash && slash > path) {
    size_t dlen = (size_t)(slash - path);
    g_dir = malloc(dlen + 1);
    if (g_dir) {
      memcpy(g_dir, path, dlen);
      g_dir[dlen] = '\0';
    }
  } else if (slash == path) {
    g_dir = strdup("/");
  } else {
    g_dir = strdup(".");
  }
  g_queue = queue;
  g_changed = changed;
  ccm_sync();
}

void ccm_watch(const char* path, void (*changed)(void)) {
  ccm_watch_on(path, dispatch_get_main_queue(), changed);
}
