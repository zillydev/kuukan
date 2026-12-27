#include "yabai_ipc.h"
#define JSMN_STATIC
#include "../vendor/jsmn.h"
#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define FAILURE_BYTE '\x07' // yabai src/misc/macros.h FAILURE_MESSAGE
#define YABAI_JSON_MAX_TOK 2048

static int tok_skip(const jsmntok_t* t, int ntok, int i) {
  if (i < 0 || i >= ntok) return ntok;
  int need = 1;
  while (need > 0 && i < ntok) {
    need += t[i].size - 1;
    i++;
  }
  return i;
}

static bool tok_eq(const char* js, const jsmntok_t* t, const char* s) {
  int n = t->end - t->start;
  return t->type == JSMN_STRING && n >= 0 && (int)strlen(s) == n
         && strncmp(js + t->start, s, (size_t)n) == 0;
}

int yabai_frame(char* out, int cap, int argc, const char** argv) {
  int payload = 1;
  for (int i = 0; i < argc; i++) payload += (int)strlen(argv[i]) + 1;
  if ((int)sizeof(int) + payload > cap) return -1;
  memcpy(out, &payload, sizeof(int));
  char* p = out + sizeof(int);
  for (int i = 0; i < argc; i++) {
    size_t n = strlen(argv[i]);
    memcpy(p, argv[i], n);
    p += n;
    *p++ = '\0';
  }
  *p++ = '\0';
  return (int)(p - out);
}

int yabai_unframe(char* payload, int len, char** argv, int max) {
  int argc = 0;
  char* end = payload + len - 1; // the message's own NUL, after the last argument's
  for (char* p = payload; p < end && argc < max; p += strlen(p) + 1) argv[argc++] = p;
  return argc;
}

// A busy yabai can take 3 s to answer a query. It still runs a command whose sender gave up, so commands get longer
// and callers query first: a hung yabai then fails the query and is never sent the command.
#define YABAI_QUERY_TIMEOUT_S 5
#define YABAI_CMD_TIMEOUT_S 15
#define YABAI_BACKOFF_S 2

static uint64_t g_retry_at = 0;

bool yabai_silent(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < g_retry_at; }

// These calls block the main queue, so after one timeout the next ones fail at once instead of adding up.
static bool yabai_exchange(int timeout_s, char* out, size_t outsz, char* err, size_t errsz,
                           int argc, const char** argv) {
  if (err && errsz) err[0] = '\0';
  if (out && outsz) out[0] = '\0';
  if (yabai_silent()) {
    if (err) snprintf(err, errsz, "yabai is not answering");
    return false;
  }
  char buf[4096];
  int total = yabai_frame(buf, sizeof(buf), argc, argv);
  if (total < 0) return false;

  const char* user = getenv("USER");
  if (!user) return false;
  char path[256];
  snprintf(path, sizeof(path), "/tmp/yabai_%s.socket", user);

  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
    if (err) snprintf(err, errsz, "yabai socket unavailable");
    close(fd);
    return false;
  }
  struct timeval tv = {.tv_sec = timeout_s};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  bool ok = send(fd, buf, (size_t)total, 0) == total;
  bool timed_out = !ok && errno == EAGAIN;
  shutdown(fd, SHUT_WR);

  char scratch[2048];
  char* dst = out ? out : scratch;
  size_t dstsz = out ? outsz : sizeof(scratch);
  size_t n = 0;
  while (ok && dstsz > 1 && n < dstsz - 1) {
    ssize_t r = recv(fd, dst + n, dstsz - 1 - n, 0);
    if (r < 0 && errno == EAGAIN) timed_out = true;
    if (r <= 0) break;
    n += (size_t)r;
  }
  close(fd);
  if (dstsz > 0) dst[n] = '\0';
  if (timed_out) {
    g_retry_at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + YABAI_BACKOFF_S * NSEC_PER_SEC;
    fprintf(stderr, "yabai: no answer to %s %s within %d s, not asking again for %d s\n",
            argc > 0 ? argv[0] : "", argc > 1 ? argv[1] : "", timeout_s, YABAI_BACKOFF_S);
    if (out && outsz) out[0] = '\0';
    if (err) snprintf(err, errsz, "yabai is not answering");
    return false;
  }
  if (n > 0 && dst[0] == FAILURE_BYTE) {
    if (err) snprintf(err, errsz, "%s", dst + 1);
    return false;
  }
  return ok;
}

bool yabai_cmd(char* err, size_t errsz, int argc, const char** argv) {
  return yabai_exchange(YABAI_CMD_TIMEOUT_S, NULL, 0, err, errsz, argc, argv);
}

bool yabai_cmdf(char* err, size_t errsz, const char* fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);

  const char* argv[16];
  int argc = 0;
  char* save = NULL;
  for (char* tok = strtok_r(line, " ", &save); tok && argc < 16;
       tok = strtok_r(NULL, " ", &save)) {
    argv[argc++] = tok;
  }
  return yabai_cmd(err, errsz, argc, argv);
}

// Scripting-addition direct wire: [int16 LE payload_len][opcode][args] to Dock.app.
static bool sa_send(const char* body, int body_len, uint8_t opcode) {
  char buf[32];
  if (body_len < 0 || body_len > (int)sizeof(buf) - 3) return false;
  int16_t payload = (int16_t)(1 + body_len);
  memcpy(buf, &payload, sizeof(payload));
  buf[2] = (char)opcode;
  if (body_len > 0) memcpy(buf + 3, body, (size_t)body_len);

  const char* user = getenv("USER");
  if (!user) return false;
  char path[256];
  snprintf(path, sizeof(path), "/tmp/yabai-sa_%s.socket", user);

  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  bool ok = connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0
            && send(fd, buf, (size_t)(3 + body_len), 0) == (ssize_t)(3 + body_len);
  close(fd);
  return ok;
}

bool yabai_sa_space_switch(uint64_t sid) {
  return sa_send((const char*)&sid, sizeof(sid), 0x02); // SA_OPCODE_SPACE_FOCUS
}

bool yabai_sa_space_destroy(uint64_t sid) {
  return sa_send((const char*)&sid, sizeof(sid), 0x04); // SA_OPCODE_SPACE_DESTROY
}

bool yabai_sa_window_to_space(uint64_t sid, uint32_t wid) {
  char body[12];
  memcpy(body, &sid, 8);
  memcpy(body + 8, &wid, 4);
  return sa_send(body, sizeof(body), 0x13); // SA_OPCODE_WINDOW_TO_SPACE
}

bool yabai_sa_window_order(uint32_t wid, int32_t order, uint32_t rel_wid) {
  char body[12];
  memcpy(body + 0, &wid, 4);
  memcpy(body + 4, &order, 4);
  memcpy(body + 8, &rel_wid, 4);
  return sa_send(body, sizeof(body), 0x10); // SA_OPCODE_WINDOW_ORDER
}

bool yabai_query(char* out, size_t outsz, int argc, const char** argv) {
  return yabai_exchange(YABAI_QUERY_TIMEOUT_S, out, outsz, NULL, 0, argc, argv);
}

int yabai_parse_display_count(const char* js, size_t len) {
  if (!js || len == 0) return -1;
  jsmntok_t* tok = malloc(YABAI_JSON_MAX_TOK * sizeof(jsmntok_t));
  if (!tok) return -1;
  jsmn_parser p;
  jsmn_init(&p);
  int ntok = jsmn_parse(&p, js, len, tok, YABAI_JSON_MAX_TOK);
  int count = -1;
  if (ntok >= 1 && tok[0].type == JSMN_ARRAY) {
    int n = 0;
    int i = 1;
    for (int e = 0; e < tok[0].size && i < ntok; e++) {
      if (tok[i].type == JSMN_OBJECT) n++;
      i = tok_skip(tok, ntok, i);
    }
    if (n > 0) count = n;
  }
  free(tok);
  return count;
}

bool yabai_parse_space_uuid(const char* js, size_t len, char* out, size_t outsz) {
  if (!js || len == 0 || !out || outsz == 0) return false;
  out[0] = '\0';
  jsmntok_t* tok = malloc(YABAI_JSON_MAX_TOK * sizeof(jsmntok_t));
  if (!tok) return false;
  jsmn_parser p;
  jsmn_init(&p);
  int ntok = jsmn_parse(&p, js, len, tok, YABAI_JSON_MAX_TOK);
  bool found = false;
  if (ntok >= 1 && tok[0].type == JSMN_OBJECT) {
    int i = 1;
    for (int k = 0; k < tok[0].size && i + 1 < ntok; k++) {
      int key = i, val = i + 1;
      i = tok_skip(tok, ntok, val);
      if (tok_eq(js, &tok[key], "uuid") && tok[val].type == JSMN_STRING) {
        // macOS gives the first space it ever created an empty UUID, so empty still identifies it.
        size_t vlen = (size_t)(tok[val].end - tok[val].start);
        size_t copy = vlen < outsz - 1 ? vlen : outsz - 1;
        memcpy(out, js + tok[val].start, copy);
        out[copy] = '\0';
        found = true;
        break;
      }
    }
  }
  free(tok);
  return found;
}

static bool tok_prim_eq(const char* js, const jsmntok_t* t, const char* s) {
  int n = t->end - t->start;
  return t->type == JSMN_PRIMITIVE && n >= 0 && (int)strlen(s) == n
         && strncmp(js + t->start, s, (size_t)n) == 0;
}

bool yabai_parse_window_detail(const char* js, size_t len, struct yabai_win_info* out) {
  if (!js || len == 0 || !out) return false;
  memset(out, 0, sizeof(*out));
  out->space = -1;
  out->display = -1;
  jsmntok_t* tok = malloc(YABAI_JSON_MAX_TOK * sizeof(jsmntok_t));
  if (!tok) return false;
  jsmn_parser p;
  jsmn_init(&p);
  int ntok = jsmn_parse(&p, js, len, tok, YABAI_JSON_MAX_TOK);
  long id_val = -1;
  if (ntok >= 1 && tok[0].type == JSMN_OBJECT) {
    int i = 1;
    for (int k = 0; k < tok[0].size && i + 1 < ntok; k++) {
      int key = i, val = i + 1;
      i = tok_skip(tok, ntok, val);
      if (tok_eq(js, &tok[key], "frame") && tok[val].type == JSMN_OBJECT) {
        int fi = val + 1;
        int got = 0;
        for (int fk = 0; fk < tok[val].size && fi + 1 < ntok; fk++) {
          int fkey = fi, fval = fi + 1;
          fi = tok_skip(tok, ntok, fval);
          if (tok[fval].type != JSMN_PRIMITIVE) continue;
          if (tok_eq(js, &tok[fkey], "x"))      { out->x = strtod(js + tok[fval].start, NULL); got |= 1; }
          else if (tok_eq(js, &tok[fkey], "y")) { out->y = strtod(js + tok[fval].start, NULL); got |= 2; }
          else if (tok_eq(js, &tok[fkey], "w")) { out->w = strtod(js + tok[fval].start, NULL); got |= 4; }
          else if (tok_eq(js, &tok[fkey], "h")) { out->h = strtod(js + tok[fval].start, NULL); got |= 8; }
        }
        out->has_frame = (got == 0xf);
        continue;
      }
      // "none" for a window in no layout tree (yabai window.c:594).
      if (tok_eq(js, &tok[key], "split-child") && tok[val].type == JSMN_STRING)
        out->is_tiled = !tok_eq(js, &tok[val], "none");
      if (tok_eq(js, &tok[key], "sub-layer") && tok[val].type == JSMN_STRING)
        out->is_above = tok_eq(js, &tok[val], "above");
      if (tok[val].type != JSMN_PRIMITIVE) continue;
      if (tok_eq(js, &tok[key], "id"))
        id_val = strtol(js + tok[val].start, NULL, 10);
      else if (tok_eq(js, &tok[key], "space"))
        out->space = (int)strtol(js + tok[val].start, NULL, 10);
      else if (tok_eq(js, &tok[key], "display"))
        out->display = (int)strtol(js + tok[val].start, NULL, 10);
      else if (tok_eq(js, &tok[key], "pid"))
        out->pid = (pid_t)strtol(js + tok[val].start, NULL, 10);
      else if (tok_eq(js, &tok[key], "is-floating"))
        out->is_floating = tok_prim_eq(js, &tok[val], "true");
      else if (tok_eq(js, &tok[key], "is-native-fullscreen"))
        out->is_native_fullscreen = tok_prim_eq(js, &tok[val], "true");
      else if (tok_eq(js, &tok[key], "is-sticky"))
        out->is_sticky = tok_prim_eq(js, &tok[val], "true");
    }
  }
  free(tok);
  if (id_val <= 0) return false;
  out->wid = (uint32_t)id_val;
  return true;
}

bool yabai_parse_window(const char* js, size_t len, uint32_t* wid, int* space, pid_t* pid) {
  struct yabai_win_info info;
  if (!yabai_parse_window_detail(js, len, &info)) return false;
  if (wid) *wid = info.wid;
  if (space) *space = info.space;
  if (pid) *pid = info.pid;
  return true;
}

int yabai_display_count(void) {
  char out[16384];
  const char* argv[] = {"query", "--displays"};
  if (!yabai_query(out, sizeof(out), 2, argv)) return -1;
  return yabai_parse_display_count(out, strlen(out));
}
