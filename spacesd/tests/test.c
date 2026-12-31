// Unit tests for spacesd's pure modules: framing, JSON parsing, bar buffer, model, ccm, papp, colours, proc.
#include <assert.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <libproc.h>
#include "../src/bar.h"
#include "../src/ccm.h"
#include "../src/colors.h"
#include "../src/config.h"
#include "../src/file.h"
#include "../src/model.h"
#include "../src/papp.h"
#include "../src/proc.h"
#include "../src/yabai_ipc.h"

static char* read_fixture(const char* path, size_t* out_len) {
  FILE* f = fopen(path, "rb");
  assert(f != NULL);
  assert(fseek(f, 0, SEEK_END) == 0);
  long sz = ftell(f);
  assert(sz > 0 && sz < (1 << 20));
  rewind(f);
  char* buf = malloc((size_t)sz + 1);
  assert(buf != NULL);
  assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
  buf[sz] = '\0';
  fclose(f);
  *out_len = (size_t)sz;
  return buf;
}

static void test_yabai_frame(void) {
  char buf[64];
  const char* argv[] = {"space", "--focus", "7"};
  int total = yabai_frame(buf, sizeof(buf), 3, argv);
  int len = 0;
  memcpy(&len, buf, sizeof(len));
  assert(len == 17);
  assert(total == 4 + 17);
  assert(memcmp(buf + 4, "space\0--focus\0007\0\0", 17) == 0);
  assert(yabai_frame(buf, 10, 3, argv) == -1);

  char* got[4];
  assert(yabai_unframe(buf + 4, len, got, 4) == 3);
  assert(strcmp(got[0], "space") == 0 && strcmp(got[1], "--focus") == 0 && strcmp(got[2], "7") == 0);
  assert(yabai_unframe(buf + 4, len, got, 2) == 2);

  // `rename ""` clears a name, so an empty argument must arrive as one.
  const char* clear[] = {"rename", ""};
  total = yabai_frame(buf, sizeof(buf), 2, clear);
  assert(yabai_unframe(buf + 4, total - 4, got, 4) == 2);
  assert(strcmp(got[0], "rename") == 0 && got[1][0] == '\0');
  total = yabai_frame(buf, sizeof(buf), 0, clear);
  assert(yabai_unframe(buf + 4, total - 4, got, 4) == 0);
}

static double elapsed_query(bool* ok) {
  char out[64];
  const char* argv[] = {"query", "--spaces"};
  uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  *ok = yabai_query(out, sizeof(out), 2, argv);
  return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / NSEC_PER_SEC;
}

// A yabai that accepts and never answers costs one timeout, and the calls after it cost nothing.
static void test_yabai_hang(void) {
  char user[32], *old = getenv("USER");
  char* saved = old ? strdup(old) : NULL;
  snprintf(user, sizeof(user), "spacesd-test-%d", (int)getpid());
  setenv("USER", user, 1);
  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/yabai_%s.socket", user);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  assert(fd >= 0 && bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0 && listen(fd, 4) == 0);

  bool ok = true;
  double first = elapsed_query(&ok);
  assert(!ok && first > 1.0 && first < 10.0);
  ok = true;
  double second = elapsed_query(&ok);
  assert(!ok && second < 0.5);

  close(fd);
  unlink(addr.sun_path);
  if (saved) setenv("USER", saved, 1);
  free(saved);
}

static void test_yabai_json(void) {
  const char* d2 = "[{\"id\":1,\"uuid\":\"AAA\",\"label\":\"has \\\"uuid\\\" inside\"},"
                   "{\"id\":2,\"uuid\":\"BBB\"}]";
  assert(yabai_parse_display_count(d2, strlen(d2)) == 2);
  assert(yabai_parse_display_count("[]", 2) == -1);
  assert(yabai_parse_display_count("{bad", 4) == -1);

  const char* sp = "{\"index\":2,\"nested\":{\"uuid\":\"WRONG\"},\"uuid\":\"REAL-UUID-1\"}";
  char uuid[40];
  assert(yabai_parse_space_uuid(sp, strlen(sp), uuid, sizeof(uuid)));
  assert(strcmp(uuid, "REAL-UUID-1") == 0);
  char tiny[5];
  assert(yabai_parse_space_uuid(sp, strlen(sp), tiny, sizeof(tiny)));
  assert(strcmp(tiny, "REAL") == 0);
  assert(!yabai_parse_space_uuid("{\"index\":2}", 11, uuid, sizeof(uuid)));
  assert(yabai_parse_space_uuid("{\"uuid\":\"\"}", 11, uuid, sizeof(uuid)) && uuid[0] == '\0');

  // Window title containing fake JSON keys must not shadow real id/space/pid fields.
  const char* win = "{\"title\":\"debug \\\"id\\\":999 \\\"space\\\":1\","
                    "\"id\":42,\"pid\":777,\"space\":3}";
  uint32_t wid = 0;
  int space = -1;
  pid_t pid = 0;
  assert(yabai_parse_window(win, strlen(win), &wid, &space, &pid));
  assert(wid == 42 && space == 3 && pid == 777);
  assert(!yabai_parse_window("{\"title\":\"no id\"}", 17, &wid, &space, &pid));

  // Real-shape yabai fixtures and >YABAI_JSON_MAX_TOK overflow guard.
  size_t flen = 0;
  char* fx_disp = read_fixture("tests/fixtures/yabai-displays.json", &flen);
  assert(yabai_parse_display_count(fx_disp, flen) == 2);
  free(fx_disp);

  char* fx_win = read_fixture("tests/fixtures/yabai-window.json", &flen);
  assert(yabai_parse_window(fx_win, flen, &wid, &space, &pid));
  assert(wid == 4821 && space == 2 && pid == 9142);
  struct yabai_win_info wi;
  assert(yabai_parse_window_detail(fx_win, flen, &wi));
  assert(wi.wid == 4821 && wi.space == 2 && wi.display == 1 && wi.pid == 9142);
  assert(wi.has_frame && wi.x == 10.0 && wi.y == 49.0 && wi.w == 1492.0 && wi.h == 923.0);
  assert(wi.is_floating && !wi.is_native_fullscreen);
  free(fx_win);

  const char* tiled_win = "{\"id\":99,\"space\":4,\"display\":2,\"pid\":123,"
                          "\"frame\":{\"x\":1520.5,\"y\":40.0,\"w\":800.0,\"h\":600.0},"
                          "\"split-child\":\"second_child\",\"sub-layer\":\"above\","
                          "\"is-floating\":false,\"is-native-fullscreen\":true,\"is-sticky\":true}";
  assert(yabai_parse_window_detail(tiled_win, strlen(tiled_win), &wi) && wi.is_tiled);
  assert(wi.is_above && wi.is_sticky);
  const char* loose_win = "{\"id\":7,\"split-child\":\"none\",\"sub-layer\":\"normal\","
                          "\"is-floating\":false,\"is-sticky\":false}";
  assert(yabai_parse_window_detail(loose_win, strlen(loose_win), &wi) && !wi.is_tiled);
  assert(!wi.is_above && !wi.is_sticky);
  assert(yabai_parse_window_detail(tiled_win, strlen(tiled_win), &wi));
  assert(wi.wid == 99 && wi.space == 4 && wi.display == 2 && wi.pid == 123);
  assert(wi.has_frame && wi.x == 1520.5 && wi.w == 800.0 && !wi.is_floating && wi.is_native_fullscreen);
  assert(yabai_parse_window_detail("{\"id\":7,\"space\":2}", 18, &wi) && !wi.has_frame && !wi.is_above && !wi.is_sticky);

  size_t big_cap = 16384;
  char* big = malloc(big_cap);
  assert(big != NULL);
  size_t off = 0;
  big[off++] = '[';
  for (int i = 0; i < 2500 && off + 4 < big_cap; i++) {
    if (i > 0) big[off++] = ',';
    big[off++] = '1';
  }
  big[off++] = ']';
  big[off] = '\0';
  assert(yabai_parse_display_count(big, off) == -1);
  free(big);
}

static void test_bar_builder(void) {
  bar_msg_begin();
  bar_msg_argf("--set");
  bar_msg_argf("space.%d", 2);
  assert(bar_msg_count() == 2);
  char snap[32];
  int n = bar_msg_snapshot(snap, sizeof(snap));
  assert(n == 14);
  assert(memcmp(snap, "--set\0space.2\0", 14) == 0);

  // Oversized argument must clamp cleanly without overflowing the internal 64 KiB buffer.
  bar_msg_begin();
  char huge[70000];
  memset(huge, 'A', sizeof(huge) - 1);
  huge[sizeof(huge) - 1] = '\0';
  bar_msg_argf("%s", huge);
  assert(bar_msg_count() == 1);
  bar_msg_argf("dropped-after-full");
  assert(bar_msg_count() == 1);
  bar_msg_begin();
}

static void test_names(void) {
  struct name_entry tbl[MAX_NAMES];
  int n = 0;
  struct sp sp[3] = {{.uuid = "live-1"}, {.uuid = "live-2"}, {.uuid = "live-3"}};

  assert(names_put(tbl, &n, "live-1", "one", sp, 3) && n == 1);
  assert(names_put(tbl, &n, "live-1", "uno", sp, 3) && n == 1 && strcmp(tbl[0].name, "uno") == 0);
  assert(!names_put(tbl, &n, "live-2", "", sp, 3) && n == 1);
  for (int i = 0; n < MAX_NAMES; i++) {
    char uuid[40];
    snprintf(uuid, sizeof(uuid), "gone-%d", i);
    assert(names_put(tbl, &n, uuid, "old", sp, 3));
  }

  // Full: a new name takes the place of the oldest unlisted space, never of a listed one.
  assert(names_put(tbl, &n, "live-2", "two", sp, 3) && n == MAX_NAMES);
  assert(strcmp(tbl[0].uuid, "live-1") == 0 && strcmp(tbl[1].uuid, "gone-1") == 0);
  assert(strcmp(tbl[MAX_NAMES - 1].uuid, "live-2") == 0 && strcmp(tbl[MAX_NAMES - 1].name, "two") == 0);
  assert(names_put(tbl, &n, "live-2", "dos", sp, 3) && n == MAX_NAMES && strcmp(tbl[1].uuid, "gone-1") == 0);

  assert(names_put(tbl, &n, "live-1", NULL, sp, 3) && n == MAX_NAMES - 1);
  assert(strcmp(tbl[0].uuid, "gone-1") == 0);
}

static void test_model(void) {
  char buf[10];
  buf[0] = '\0';
  size_t off = 0;
  buf_appendf(buf, sizeof(buf), &off, "hello");
  assert(off == 5 && strcmp(buf, "hello") == 0);
  buf_appendf(buf, sizeof(buf), &off, " world!!!");
  assert(off == 9 && strcmp(buf, "hello wor") == 0);
  buf_appendf(buf, sizeof(buf), &off, "more");
  assert(off == 9 && strcmp(buf, "hello wor") == 0);

  struct sp sp[6] = {
    {.sid = 1, .uuid = "u1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "u2", .display = 1, .mc = 2},
    {.sid = 3, .uuid = "u3", .display = 1, .mc = 3},
    {.sid = 4, .uuid = "u4", .display = 2, .mc = 4},
    {.sid = 5, .uuid = "u5", .display = 2, .mc = 5},
    {.sid = 6, .uuid = "u6", .display = 2, .mc = 6},
  };
  pair_spaces(sp, 6, 1);
  for (int i = 0; i < 6; i++) assert(sp[i].pair == -1);

  pair_spaces(sp, 6, 2);
  assert(sp[0].pair == -1);
  assert(sp[1].pair == 3 && sp[3].pair == 1);
  assert(sp[2].pair == 4 && sp[4].pair == 2);
  assert(sp[5].pair == -1);

  // alt+3 with two workspaces must not reach display 2, whose spaces come next in Mission Control.
  assert(workspace_index(sp, 6, 1) == 1 && workspace_index(sp, 6, 2) == 2);
  assert(workspace_index(sp, 6, 3) == -1 && workspace_index(sp, 6, 0) == -1);

  struct sid_set seen = {{1, 2}, 2};
  assert(find_new_space_in(sp, 3, &seen) == 2);
  assert(find_new_space_in(sp, 2, &seen) == -1);
  assert(find_new_space_in(sp, 4, &seen) == -1); // two new ones: unclear which

  struct pin_entry pins[2];
  int npins = 0;
  assert(pin_find(pins, npins, 10) == -1);
  assert(pin_add(pins, &npins, 2, 10) == &pins[0] && npins == 1);
  assert(pin_add(pins, &npins, 2, 10) == &pins[0] && npins == 1);
  assert(pin_add(pins, &npins, 2, 20) == &pins[1] && npins == 2);
  assert(pin_add(pins, &npins, 2, 30) == NULL && npins == 2);
  struct pin_entry pin_removed;
  assert(pin_remove(pins, &npins, 10, &pin_removed) && pin_removed.wid == 10 && npins == 1);
  assert(pin_find(pins, npins, 20) == 0 && !pin_remove(pins, &npins, 10, NULL));
  sp[3].fullscreen = true;
  assert(find_new_space_in(sp, 4, &seen) == 2);
  sp[3].fullscreen = false;
  sp[2].unsure = true;
  assert(find_new_space_in(sp, 3, &seen) == -1 && !spaces_sound(sp, 6));
  sp[2].unsure = false;
  assert(spaces_sound(sp, 6));

  // The pair file: an empty UUID keeps its place, and a malformed line does not shift the ones after it.
  char pbuf[256] = "";
  size_t poff = 0;
  pairs_append(pbuf, sizeof(pbuf), &poff, "u4", "");
  pairs_append(pbuf, sizeof(pbuf), &poff, "u5", "u3");
  assert(strcmp(pbuf, "u4 first\nu5 u3\n") == 0);
  struct space_pair pairs[4];
  assert(pairs_parse(pbuf, pairs, 4) == 2 && strcmp(pairs[0].primary, "") == 0 && strcmp(pairs[1].mirror, "u5") == 0);
  assert(pairs_parse("u4 \nu5 u3\na b c\n\nu6 -", pairs, 4) == 2 && strcmp(pairs[0].mirror, "u5") == 0
         && strcmp(pairs[1].primary, "-") == 0);

  // u6 is surplus, but only a record whose workspace is gone makes it an orphan.
  assert(orphan_mirror(sp, 6, pairs, 2) == -1);
  assert(pairs_parse("u4 u2\nu5 u3\nu6 gone\n", pairs, 4) == 3);
  assert(orphan_mirror(sp, 6, pairs, 3) == 5 && !pairs_swapped(sp, 6, pairs, 3));
  assert(orphan_mirror(sp, 5, pairs, 3) == -1);
  int from = 0, to = 0;
  assert(!misplaced_mirror(sp, 6, pairs, 3, &from, &to));
  assert(pairs_parse("u5 u2\nu4 u3\n", pairs, 4) == 2);
  assert(misplaced_mirror(sp, 6, pairs, 2, &from, &to) && from == 3 && to == 4);
  assert(pairs_parse("u2 u5\n", pairs, 4) == 1 && pairs_swapped(sp, 6, pairs, 1));

  assert(pick_destroy_neighbor(sp, 6, 2) == 1); // prefers left
  assert(pick_destroy_neighbor(sp, 6, 1) == 2); // falls back to right
  assert(pick_destroy_neighbor(sp, 2, 1) == -1); // only general space

  // plan_destroy: dual-display middle, first, only general, pinned, unpaired.
  struct sp d2sp[7] = {
    {.sid = 1, .uuid = "p1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "g1", .display = 1, .mc = 2},
    {.sid = 3, .uuid = "g2", .display = 1, .mc = 3},
    {.sid = 4, .uuid = "g3", .display = 1, .mc = 4},
    {.sid = 5, .uuid = "m1", .display = 2, .mc = 5},
    {.sid = 6, .uuid = "m2", .display = 2, .mc = 6},
    {.sid = 7, .uuid = "m3", .display = 2, .mc = 7},
  };
  pair_spaces(d2sp, 7, 2);
  struct destroy_plan dp = plan_destroy(d2sp, 7, 2, d2sp[2].pair); // mc=3 (g2) -> left g1, mirror m2 -> m1
  assert(dp.allowed && dp.d1_target == 1 && dp.mirror == 5 && dp.mirror_target == 4);

  dp = plan_destroy(d2sp, 7, 1, d2sp[1].pair); // mc=2 (g1) -> right g2, mirror m1 -> m2
  assert(dp.allowed && dp.d1_target == 2 && dp.mirror == 4 && dp.mirror_target == 5);

  dp = plan_destroy(d2sp, 7, 0, d2sp[0].pair); // pinned refused
  assert(!dp.allowed);

  // Dual display with only 1 general space: D1 falls back to pinned, D2's last space is not destroyed.
  struct sp d2one[3] = {
    {.sid = 1, .uuid = "p1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "g1", .display = 1, .mc = 2},
    {.sid = 3, .uuid = "m1", .display = 2, .mc = 3},
  };
  pair_spaces(d2one, 3, 2);
  dp = plan_destroy(d2one, 3, 1, d2one[1].pair);
  assert(dp.allowed && dp.d1_target == 0 && dp.mirror == -1 && dp.mirror_target == -1);

  // Single display with only 1 general space: falls back to pinned.
  struct sp d1one[2] = {
    {.sid = 1, .uuid = "p1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "g1", .display = 1, .mc = 2},
  };
  pair_spaces(d1one, 2, 1);
  dp = plan_destroy(d1one, 2, 1, d1one[1].pair);
  assert(dp.allowed && dp.d1_target == 0 && dp.mirror == -1 && dp.mirror_target == -1);

  // Already-desynced unpaired primary (D1 has 3 generals, D2 has 2): destroying mc=4 leaves D2 alone.
  struct sp desync[6] = {
    {.sid = 1, .uuid = "p1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "g1", .display = 1, .mc = 2},
    {.sid = 3, .uuid = "g2", .display = 1, .mc = 3},
    {.sid = 4, .uuid = "g3", .display = 1, .mc = 4},
    {.sid = 5, .uuid = "m1", .display = 2, .mc = 5},
    {.sid = 6, .uuid = "m2", .display = 2, .mc = 6},
  };
  pair_spaces(desync, 6, 2);
  dp = plan_destroy(desync, 6, 3, desync[3].pair);
  assert(dp.allowed && dp.d1_target == 2 && dp.mirror == -1 && dp.mirror_target == -1);

  // A fullscreen space on each display: listed and indexed, but not numbered, paired, or a destroy target.
  struct sp fs[8] = {
    {.sid = 1, .uuid = "p1", .display = 1, .mc = 1},
    {.sid = 2, .uuid = "g1", .display = 1, .mc = 2},
    {.sid = 3, .uuid = "f1", .display = 1, .mc = 3, .fullscreen = true},
    {.sid = 4, .uuid = "g2", .display = 1, .mc = 4},
    {.sid = 5, .uuid = "m1", .display = 2, .mc = 5},
    {.sid = 6, .uuid = "f2", .display = 2, .mc = 6, .fullscreen = true},
    {.sid = 7, .uuid = "m2", .display = 2, .mc = 7},
    {.sid = 8, .uuid = "f3", .display = 2, .mc = 8, .fullscreen = true},
  };
  pair_spaces(fs, 8, 2);
  assert(fs[1].num == 1 && fs[2].num == 0 && fs[3].num == 2 && fs[4].num == 0);
  assert(fs[1].pair == 4 && fs[3].pair == 6);
  assert(fs[2].pair == -1 && fs[5].pair == -1 && fs[7].pair == -1);
  assert(workspace_index(fs, 8, 2) == 3 && workspace_index(fs, 8, 3) == -1);
  assert(last_space_on(fs, 8, 1) == 3 && last_space_on(fs, 8, 2) == 6);
  dp = plan_destroy(fs, 8, 3, fs[3].pair);
  assert(dp.allowed && dp.d1_target == 1 && dp.mirror == 6 && dp.mirror_target == 4);
  assert(!plan_destroy(fs, 8, 2, fs[2].pair).allowed);

  // CLI argument parsing: reject stray positional args so they never start a duplicate daemon.
  bool shadow = true;
  char* a_daemon[] = {"spacesd"};
  assert(parse_cli_args(1, a_daemon, &shadow) == CLI_DAEMON && !shadow);
  char* a_shadow[] = {"spacesd", "--shadow"};
  assert(parse_cli_args(2, a_shadow, &shadow) == CLI_DAEMON && shadow);
  char* a_client[] = {"spacesd", "-m", "status"};
  assert(parse_cli_args(3, a_client, &shadow) == CLI_CLIENT);
  char* a_help[] = {"spacesd", "--help"};
  assert(parse_cli_args(2, a_help, &shadow) == CLI_HELP);
  char* a_bare_m[] = {"spacesd", "-m"};
  assert(parse_cli_args(2, a_bare_m, &shadow) == CLI_ERR);
  char* a_typo[] = {"spacesd", "status"};
  assert(parse_cli_args(2, a_typo, &shadow) == CLI_ERR);
  char* a_extra[] = {"spacesd", "--shadow", "extra"};
  assert(parse_cli_args(3, a_extra, &shadow) == CLI_ERR);

  // Hotkeys act on what was on screen at the press; a bar that reloads during a hang still needs its repaint.
  const char* hotkeys[] = {"focus", "send", "app", "create", "destroy", "move", "rename", "maximize", "snap", "center",
                           "theater", "pin", "fullscreen"};
  for (size_t i = 0; i < sizeof(hotkeys) / sizeof(*hotkeys); i++) assert(command_expires(hotkeys[i]));
  assert(!command_expires("repaint") && !command_expires("status") && !command_expires("version"));

  // Staleness: the wait counts from the arrival or from the last command's start, whichever is later.
  assert(!request_is_stale(5000, 0, 0, 0, 5000));
  assert(!request_is_stale(5000, 0, 0, 0, 5000 + STALE_MS) && request_is_stale(5000, 0, 0, 0, 5001 + STALE_MS));
  assert(request_is_stale(5000, 4900, 0, 0, 10000));
  assert(!request_is_stale(5000, 7000, 0, 0, 7500));
  assert(request_is_stale(5000, 7000, 0, 0, 7001 + STALE_MS));

  // A stall from 100 s to 115 s: presses late in it have waited under a second, but were still made blind.
  assert(request_is_stale(114200, 100000, 100000, 115000, 115000));
  assert(request_is_stale(114300, 100000, 100000, 115000, 115000));
  assert(!request_is_stale(115000, 100000, 100000, 115000, 115000));
  // Type-ahead within a command's first second is kept.
  assert(!request_is_stale(100800, 100000, 100000, 101500, 101500));
  assert(!request_is_stale(100000 + STALE_MS, 100000, 100000, 101500, 101500));

  // Usable area below the bar, and centring in it.
  struct rect disp = {0.0, 0.0, 1512.0, 982.0};
  struct rect u = display_usable_rect(disp, 39);
  assert(u.x == 0.0 && u.y == 39.0 && u.w == 1512.0 && u.h == 943.0);

  struct rect c16_9 = center_rect(disp, 39, 1512.0, 850.0);
  assert(c16_9.x == 0.0 && c16_9.y == 86.0 && c16_9.w == 1512.0 && c16_9.h == 850.0);

  struct rect c4_3 = center_rect(disp, 39, 1257.0, 943.0);
  assert(c4_3.x == 128.0 && c4_3.y == 39.0 && c4_3.w == 1257.0 && c4_3.h == 943.0);

  struct rect disp2 = {1512.0, -200.0, 2560.0, 1440.0};
  struct rect c2 = center_rect(disp2, 39, 1920.0, 1080.0);
  assert(c2.x == 1832.0 && c2.y == -1.0 && c2.w == 1920.0 && c2.h == 1080.0);

  struct rect over = center_rect(disp, 39, 2000.0, 1200.0);
  assert(over.x == 0.0 && over.y == 39.0);
  struct rect odd_center = center_rect((struct rect){-1512.0, 982.0, 1512.0, 982.0}, 39, 501.0, 400.0);
  assert(odd_center.x == -1007.0 && odd_center.y == 1293.0 && odd_center.w == 501.0 && odd_center.h == 400.0);
  struct rect over_left = center_rect((struct rect){-1512.0, -982.0, 1512.0, 982.0}, 39, 1600.0, 300.0);
  assert(over_left.x == -1512.0 && over_left.y == -622.0 && over_left.w == 1600.0);

  // Snap targets: the halves meet and cover the usable area on any display, odd widths included.
  const struct rect snap_disps[] = {
    disp, disp2, {0.0, 0.0, 1511.0, 982.0}, {-1921.0, -300.0, 1921.0, 1080.0}, {-1080.0, 982.0, 1080.0, 1920.0},
  };
  for (size_t i = 0; i < sizeof(snap_disps) / sizeof(*snap_disps); i++) {
    struct rect area = display_usable_rect(snap_disps[i], 39);
    struct rect full = snap_rect(snap_disps[i], 39, SNAP_FULL);
    struct rect l = snap_rect(snap_disps[i], 39, SNAP_LEFT), r = snap_rect(snap_disps[i], 39, SNAP_RIGHT);
    assert(full.x == area.x && full.y == area.y && full.w == area.w && full.h == area.h);
    assert(l.x == area.x && l.x + l.w == r.x && r.x + r.w == area.x + area.w);
    assert(r.w - l.w >= 0.0 && r.w - l.w <= 1.0);
    assert(l.y == area.y && r.y == area.y && l.h == area.h && r.h == area.h);
  }
  struct rect odd_l = snap_rect(snap_disps[3], 39, SNAP_LEFT), odd_r = snap_rect(snap_disps[3], 39, SNAP_RIGHT);
  assert(odd_l.x == -1921.0 && odd_l.y == -261.0 && odd_l.w == 960.0 && odd_l.h == 1041.0);
  assert(odd_r.x == -961.0 && odd_r.y == -261.0 && odd_r.w == 961.0 && odd_r.h == 1041.0);

  // A window sent to another display: moved inside the usable area, shrunk only where it is larger.
  struct rect big = fit_rect(u, (struct rect){0.0, -59.0, 1920.0, 1041.0});
  assert(big.x == 0.0 && big.y == 39.0 && big.w == 1512.0 && big.h == 943.0);
  struct rect wide = fit_rect(u, (struct rect){-20.0, 300.0, 1800.0, 400.0});
  assert(wide.x == 0.0 && wide.y == 300.0 && wide.w == 1512.0 && wide.h == 400.0);
  struct rect past = fit_rect(u, (struct rect){1200.0, 700.0, 600.0, 500.0});
  assert(past.x == 912.0 && past.y == 482.0 && past.w == 600.0 && past.h == 500.0);
  struct rect fits = fit_rect(u, (struct rect){100.0, 60.0, 800.0, 600.0});
  assert(fits.x == 100.0 && fits.y == 60.0 && fits.w == 800.0 && fits.h == 600.0);
  struct rect left = fit_rect((struct rect){-1920.0, 39.0, 1920.0, 1041.0}, (struct rect){-2000.0, 0.0, 500.0, 500.0});
  assert(left.x == -1920.0 && left.y == 39.0 && left.w == 500.0 && left.h == 500.0);

  struct rect hang = rect_onto_display(disp, 39, (struct rect){1400.0, 0.0, 800.0, 600.0});
  assert(hang.x == 1400.0 && hang.y == 0.0 && hang.w == 800.0 && hang.h == 600.0);
  struct rect other = rect_onto_display(disp, 39, (struct rect){4112.0, 300.0, 800.0, 600.0});
  assert(other.x == 712.0 && other.y == 300.0 && other.w == 800.0 && other.h == 600.0);
  struct rect above = rect_onto_display(disp, 39, (struct rect){0.0, -1080.0, 1920.0, 1041.0});
  assert(above.x == 0.0 && above.y == 39.0 && above.w == 1512.0 && above.h == 943.0);

  // Terminal lands on the nearest cell: 758x949 when asked for 756x943 (macOS 27.0).
  struct rect half = {756.0, 39.0, 756.0, 943.0};
  assert(frame_reached(half, half));
  assert(frame_reached(half, (struct rect){756.4, 38.6, 756.0, 943.0}));
  assert(frame_reached(half, (struct rect){756.0, 39.0, 758.0, 949.0}));
  assert(frame_reached(half, (struct rect){756.0, 39.0, 750.0, 938.0}));
  assert(!frame_reached(half, (struct rect){756.0, 39.0, 756.0 - CELL_SLACK, 943.0}));
  assert(!frame_reached(half, (struct rect){756.0, 39.0, 756.0, 943.0 - CELL_SLACK}));
  assert(!frame_reached(half, (struct rect){756.0, 39.0, 756.0 + CELL_SLACK / 2.0, 943.0}));
  assert(!frame_reached(half, (struct rect){756.0, 39.0, 756.0, 943.0 + CELL_SLACK / 2.0}));
  assert(!frame_reached(half, (struct rect){757.0, 39.0, 756.0, 943.0}));
  assert(!frame_reached(half, (struct rect){0.0, 39.0, 756.0, 943.0}));
  assert(!frame_reached(half, (struct rect){756.0, 200.0, 756.0, 943.0}));

  // Theater table add/find/remove and per-display bar plan.
  struct theater_entry tbl[4];
  int ntbl = 0;
  struct theater_entry* te = theater_add(tbl, &ntbl, 4, "u2");
  assert(te != NULL && ntbl == 1 && theater_find(tbl, ntbl, "u2") == 0);
  assert(theater_add(tbl, &ntbl, 4, "u2") == te && ntbl == 1);
  assert(theater_add(tbl, &ntbl, 4, "u4") != NULL && ntbl == 2);

  char csv[32];
  sp[1].visible = true; // d1 u2 visible (in theater)
  sp[3].visible = true; // d2 u4 visible (in theater)
  assert(theater_bar_plan(sp, 6, 2, tbl, ntbl, csv, sizeof(csv)) == THEATER_BAR_ALL_THEATER);
  assert(csv[0] == '\0');

  struct theater_entry removed;
  assert(theater_remove(tbl, &ntbl, "u4", &removed) && strcmp(removed.uuid, "u4") == 0 && ntbl == 1);
  assert(!theater_remove(tbl, &ntbl, "u4", NULL));
  assert(theater_bar_plan(sp, 6, 2, tbl, ntbl, csv, sizeof(csv)) == THEATER_BAR_PARTIAL);
  assert(strcmp(csv, "2") == 0);

  sp[1].visible = false;
  sp[2].visible = true; // d1 switched to u3 (not in theater)
  assert(theater_bar_plan(sp, 6, 2, tbl, ntbl, csv, sizeof(csv)) == THEATER_BAR_ALL_NORMAL);
  assert(strcmp(csv, "all") == 0);

  // macOS gives the first space it made an empty UUID.
  assert(theater_find(tbl, ntbl, "") < 0);
  assert(theater_add(tbl, &ntbl, 4, "") != NULL && theater_find(tbl, ntbl, "") == 1);
  assert(theater_remove(tbl, &ntbl, "", NULL) && ntbl == 1);
}

static void test_ccm(void) {
  char tmpl[] = "/tmp/spacesd_test_ccm_XXXXXX";
  int fd = mkstemp(tmpl);
  assert(fd >= 0);
  FILE* f = fdopen(fd, "w");
  assert(f != NULL);
  fprintf(f, "{\"sessions\":{"
             "\"a\":{\"state\":\"unread\",\"window\":101,\"cwd\":\"/x\"},"
             "\"b\":{\"state\":\"running\",\"window\":202},"
             "\"w\":{\"state\":\"waiting\",\"window\":250},"
             "\"g\":{\"state\":\"background\",\"background\":true,\"window\":260},"
             "\"u\":{\"state\":\"unread\",\"background\":true,\"window\":270},"
             "\"c\":{\"state\":\"idle\",\"window\":303},"
             "\"d\":{\"state\":\"unread\",\"window\":null}}}");
  fclose(f);
  struct ccm_session s[8];
  int n = ccm_load(tmpl, s, 8);
  assert(n == 5);
  int waiting = 0, unread = 0, running = 0, background = 0;
  for (int i = 0; i < n; i++) {
    waiting += s[i].waiting;
    unread += s[i].unread;
    running += s[i].running;
    background += s[i].background;
  }
  assert(waiting == 1 && unread == 2 && running == 1 && background == 2);
  assert(ccm_load("/nonexistent", s, 8) == 0);

  // Deeply nested JSON exercises iterative tok_skip without stack overflow.
  f = fopen(tmpl, "w");
  assert(f != NULL);
  fprintf(f, "{\"junk\":");
  for (int i = 0; i < 400; i++) fputc('[', f);
  for (int i = 0; i < 400; i++) fputc(']', f);
  fprintf(f, ",\"sessions\":{\"x\":{\"state\":\"running\",\"window\":55}}}");
  fclose(f);
  n = ccm_load(tmpl, s, 8);
  assert(n == 1 && s[0].wid == 55 && s[0].running == 1);
  unlink(tmpl);

  // Real-shape claude-manager session-status.json fixture.
  n = ccm_load("tests/fixtures/session-status.json", s, 8);
  assert(n == 5);
  int fx_waiting = 0, fx_unread = 0, fx_running = 0, fx_bg = 0, fx_both = 0;
  for (int i = 0; i < n; i++) {
    if (s[i].wid == 4821) { assert(s[i].running == 1 && !s[i].unread && !s[i].waiting && !s[i].background); fx_running++; }
    if (s[i].wid == 5104) { assert(s[i].unread == 1 && !s[i].running && !s[i].waiting && !s[i].background); fx_unread++; }
    if (s[i].wid == 5201) { assert(s[i].waiting == 1 && !s[i].unread && !s[i].running && !s[i].background); fx_waiting++; }
    if (s[i].wid == 5302) { assert(s[i].background == 1 && !s[i].unread && !s[i].running && !s[i].waiting); fx_bg++; }
    if (s[i].wid == 5403) { assert(s[i].unread == 1 && s[i].background == 1 && !s[i].running && !s[i].waiting); fx_both++; }
  }
  assert(fx_running == 1 && fx_unread == 1 && fx_waiting == 1 && fx_bg == 1 && fx_both == 1);
}

static void test_papp_and_colors(void) {
  const char* names[] = {"Slack", "Discord", "Beeper"};
  char r[3][PAPP_LABEL_MAX];
  struct dock_badge d[] = {
    {"Finder", "2"}, {"Slack", "\xe2\x80\xa2"}, {"Discord", "3"}, {"Beeper", "1"},
  };
  papp_match(d, 4, 3, names, r);
  assert(strcmp(r[0], "dot") == 0 && strcmp(r[1], "3") == 0 && strcmp(r[2], "1") == 0);

  struct dock_badge e[] = {{"Finder", "2"}, {"Slack", "7"}, {"Beeper", ""}};
  papp_match(e, 3, 3, names, r);
  assert(strcmp(r[0], "7") == 0 && strcmp(r[1], "off") == 0 && strcmp(r[2], "off") == 0);

  papp_match(NULL, 0, 3, names, r);
  assert(strcmp(r[0], "off") == 0 && strcmp(r[1], "off") == 0 && strcmp(r[2], "off") == 0);

  const char *bg, *fg;
  space_colors(false, 0, 0, 0, 0, &bg, &fg); assert(!strcmp(bg, COL_REST_BG) && !strcmp(fg, COL_DEFAULT));
  space_colors(false, 0, 0, 0, 1, &bg, &fg); assert(!strcmp(bg, COL_REST_BG) && !strcmp(fg, COL_BACKGROUND));
  space_colors(false, 0, 0, 2, 1, &bg, &fg); assert(!strcmp(bg, COL_REST_BG) && !strcmp(fg, COL_RUNNING));
  space_colors(false, 0, 1, 2, 1, &bg, &fg); assert(!strcmp(bg, COL_REST_BG) && !strcmp(fg, COL_UNREAD));
  space_colors(false, 1, 1, 2, 1, &bg, &fg); assert(!strcmp(bg, COL_REST_BG) && !strcmp(fg, COL_WAITING));
  space_colors(true,  0, 0, 0, 0, &bg, &fg); assert(!strcmp(bg, COL_SEL_BG)     && !strcmp(fg, COL_SEL_FG));
  space_colors(true,  0, 0, 0, 1, &bg, &fg); assert(!strcmp(bg, COL_BACKGROUND) && !strcmp(fg, COL_SEL_FG));
  space_colors(true,  0, 0, 1, 1, &bg, &fg); assert(!strcmp(bg, COL_RUNNING)    && !strcmp(fg, COL_SEL_FG));
  space_colors(true,  0, 1, 1, 0, &bg, &fg); assert(!strcmp(bg, COL_UNREAD)     && !strcmp(fg, COL_SEL_FG));
  space_colors(true,  1, 1, 1, 1, &bg, &fg); assert(!strcmp(bg, COL_WAITING)    && !strcmp(fg, COL_SEL_FG));
}

static void test_config(void) {
  struct kuukan_config cfg;
  config_init_defaults(&cfg, "/Users/test");
  assert(cfg.npapps == 3);
  assert(strcmp(cfg.papps[0].app, "Slack") == 0 && strcmp(cfg.papps[0].item, "app.Slack") == 0);
  assert(strcmp(cfg.ccm_path, "/Users/test/.config/claude-code-manager/session-status.json") == 0);
  assert(strcmp(cfg.colors.sel_bg, COL_SEL_BG) == 0);
  assert(cfg.bar_height == 39 && cfg.w_battery && cfg.w_volume && cfg.w_cpu_ram && cfg.w_theme && cfg.w_okiro && cfg.w_media);
  assert(cfg.ntodos == 2 && strcmp(cfg.todos[0], "todo.personal") == 0 && strcmp(cfg.todos[1], "todo.work") == 0);

  char tmpl[] = "/tmp/spacesd_test_cfg_XXXXXX";
  int fd = mkstemp(tmpl);
  assert(fd >= 0);
  FILE* f = fdopen(fd, "w");
  assert(f != NULL);
  fprintf(f, "{\"bar\":{\"height\":44,\"colors\":{\"mauve\":\"0xff112233\",\"text\":\"0xff445566\"}},"
             "\"widgets\":{\"battery\":{\"enabled\":false},\"okiro\":{\"enabled\":false},\"media\":{\"enabled\":false},"
             "\"todos\":[{\"id\":\"todo.inbox\",\"file\":\"~/inbox.md\"}]},"
             "\"pinned_apps\":["
             "{\"id\":\"Mail\",\"app\":\"Apple Mail\",\"bar\":true},"
             "{\"id\":\"Notes\",\"app\":\"Notes\",\"bar\":false}"
             "],"
             "\"session_status_file\":\"~/custom/status.json\"}");
  fclose(f);
  assert(config_apply_file(&cfg, tmpl, "/Users/test"));
  assert(cfg.bar_height == 44 && !cfg.w_battery && cfg.w_volume && cfg.w_theme && !cfg.w_okiro && !cfg.w_media);
  assert(cfg.ntodos == 1 && strcmp(cfg.todos[0], "todo.inbox") == 0);
  assert(cfg.npapps == 1);
  assert(strcmp(cfg.papps[0].app, "Apple Mail") == 0 && strcmp(cfg.papps[0].item, "app.Mail") == 0);
  assert(strcmp(cfg.ccm_path, "/Users/test/custom/status.json") == 0);
  assert(strcmp(cfg.colors.sel_bg, "0xff112233") == 0);
  assert(strcmp(cfg.colors.def, "0xff445566") == 0);
  assert(strcmp(cfg.colors.rest_bg, COL_REST_BG) == 0);

  const char *bg, *fg;
  space_colors_pal(&cfg.colors, true, 0, 0, 0, 0, &bg, &fg);
  assert(strcmp(bg, "0xff112233") == 0 && strcmp(fg, COL_SEL_FG) == 0);

  // Explicit empty pinned_apps and null session_status_file disable both features.
  f = fopen(tmpl, "w");
  assert(f != NULL);
  fprintf(f, "{\"pinned_apps\":[],\"session_status_file\":null}");
  fclose(f);
  assert(config_apply_file(&cfg, tmpl, "/Users/test"));
  assert(cfg.npapps == 0);
  assert(cfg.ccm_path[0] == '\0');
  assert(!config_apply_file(&cfg, "/nonexistent", "/Users/test"));

  // What scripts/merged-config.sh refuses or leaves out for the bar and yabai is left out here too.
  const struct { const char* text; bool ok; int height; } files[] = {
    {"{\"bar\": {\"height\": 50}, \"hotkeys\": false, \"widgets\": {\"clock\": false}}", true, 50},
    {"{\"bar\": {\"height\": \"60\"}}", true, 39}, {"{\"bar\": {\"height\": 39.5}}", true, 39}, {"{\"bar\": {\"height\": 500}}", true, 39},
    {"{\"bar\": {\"height\": 50,}}", false, 39}, {"{\"bar\": {\"height\": 50}", false, 39}, {"{\"bar\" {\"height\": 50}}", false, 39},
    {"{\"bar\": {\"height\": 50}} {}", false, 39}, {"[\"bar\"]", false, 39}, {"", false, 39}, {"{\"bar\": {\"height\": 5x}}", false, 39},
    {" { \"a\" : [ 1 , -2.5e3 , \"\\\"\\u00e9\" , [ ] , { } , null ] , \"bar\" : { \"height\" : 50 } } \n", true, 50},
  };
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
    f = fopen(tmpl, "w");
    assert(f != NULL && fputs(files[i].text, f) >= 0 && fclose(f) == 0);
    config_init_defaults(&cfg, "/Users/test");
    assert(config_apply_file(&cfg, tmpl, "/Users/test") == files[i].ok);
    assert(cfg.bar_height == files[i].height);
  }
  unlink(tmpl);

  // Contract check: real repo config.default.json must match config_init_defaults().
  struct kuukan_config def, from_file;
  config_init_defaults(&def, "/Users/test");
  memset(&from_file, 0, sizeof(from_file));
  from_file.colors = color_palette_default();
  assert(config_apply_file(&from_file, "../config.default.json", "/Users/test"));
  assert(from_file.bar_height == def.bar_height);
  assert(from_file.w_battery == def.w_battery && from_file.w_volume == def.w_volume);
  assert(from_file.w_cpu_ram == def.w_cpu_ram && from_file.w_theme == def.w_theme && from_file.w_okiro == def.w_okiro && from_file.w_media == def.w_media);
  assert(from_file.ntodos == def.ntodos);
  for (int i = 0; i < def.ntodos; i++)
    assert(strcmp(from_file.todos[i], def.todos[i]) == 0);
  assert(from_file.npapps == def.npapps);
  for (int i = 0; i < def.npapps; i++) {
    assert(strcmp(from_file.papps[i].app, def.papps[i].app) == 0);
    assert(strcmp(from_file.papps[i].item, def.papps[i].item) == 0);
  }
  assert(strcmp(from_file.ccm_path, def.ccm_path) == 0);
  assert(strcmp(from_file.colors.sel_bg, def.colors.sel_bg) == 0);
  assert(strcmp(from_file.colors.sel_fg, def.colors.sel_fg) == 0);
  assert(strcmp(from_file.colors.rest_bg, def.colors.rest_bg) == 0);
  assert(strcmp(from_file.colors.papp_badge, def.colors.papp_badge) == 0);
  assert(strcmp(from_file.colors.waiting, def.colors.waiting) == 0);
  assert(strcmp(from_file.colors.unread, def.colors.unread) == 0);
  assert(strcmp(from_file.colors.running, def.colors.running) == 0);
  assert(strcmp(from_file.colors.background, def.colors.background) == 0);
  assert(strcmp(from_file.colors.def, def.colors.def) == 0);
  assert(strcmp(from_file.colors.subtext, def.colors.subtext) == 0);
}

static void test_autofocus_model(void) {
  struct zwin z[] = {
    {.wid = 10, .pid = 500, .is_front = true},
    {.wid = 20, .pid = 999, .is_front = false}, // self_pid (backdrop)
    {.wid = 30, .pid = 600, .is_front = false},
    {.wid = 40, .pid = 700, .is_front = false},
  };
  assert(autofocus_has_front_window(z, 4, 500, NULL, 0));
  // PSN match counts as front even when PWA helper pid differs from front_pid.
  assert(autofocus_has_front_window(z, 4, 501, NULL, 0));
  assert(!autofocus_has_front_window(z + 1, 3, 500, NULL, 0));
  // Departing wid is excluded immediately even while still fading out in WindowServer.
  uint32_t skip[] = {10};
  assert(!autofocus_has_front_window(z, 4, 500, skip, 1));

  struct zwin cands[4];
  int nc = autofocus_pick_candidates(z, 4, 500, 999, NULL, 0, cands, 4);
  assert(nc == 2);
  assert(cands[0].wid == 30 && cands[0].pid == 600);
  assert(cands[1].wid == 40 && cands[1].pid == 700);
  uint32_t skip_cand[] = {30};
  nc = autofocus_pick_candidates(z, 4, 500, 999, skip_cand, 1, cands, 4);
  assert(nc == 1 && cands[0].wid == 40);

  struct autofocus_state st = {0};
  uint64_t seq = 0;

  // Activating an app with no window on this space must not fire on later AX events.
  autofocus_on_app_activated(&st, 100, 500, false);
  assert(!autofocus_on_window_event(&st, 100, 500, 999, true, false, false, 1, 1, &seq));

  // Once the app has a window on the active space, losing it arms a settle sequence.
  assert(!autofocus_on_window_event(&st, 100, 500, 999, true, false, true, 1, 1, &seq));
  assert(st.had_window);
  assert(autofocus_on_window_event(&st, 100, 500, 999, true, false, false, 1, 1, &seq));
  assert(st.pending && seq > 0);
  // Duplicate notification while already armed does not re-arm.
  assert(!autofocus_on_window_event(&st, 100, 500, 999, true, false, false, 1, 1, &seq));
  // Wrong sequence is ignored without clearing pending.
  assert(!autofocus_should_focus_on_settle(&st, seq + 99, 100, 500, 999, true, false, false, 1, 1));
  assert(st.pending);
  // Matching settle succeeds and clears pending + had_window.
  assert(autofocus_should_focus_on_settle(&st, seq, 100, 500, 999, true, false, false, 1, 1));
  assert(!st.pending && !st.had_window);

  // Guards on settle: termination, hide, space change, gen/app_gen bump, busy, window replacement.
  autofocus_on_app_activated(&st, 100, 500, true);
  assert(autofocus_on_window_event(&st, 100, 500, 999, true, false, false, 2, 3, &seq));
  autofocus_on_app_terminated(&st, 500);
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 500, 999, true, false, false, 2, 3));

  autofocus_on_app_activated(&st, 100, 501, true);
  assert(autofocus_on_window_event(&st, 100, 501, 999, true, false, false, 2, 3, &seq));
  autofocus_on_app_hidden(&st, 501);
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 501, 999, true, false, false, 2, 3));

  autofocus_on_app_activated(&st, 100, 501, true);
  assert(autofocus_on_window_event(&st, 100, 501, 999, true, false, false, 2, 3, &seq));
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 501, 999, true, false, false, 3, 3));

  autofocus_on_app_activated(&st, 100, 501, true);
  assert(autofocus_on_window_event(&st, 100, 501, 999, true, false, false, 2, 3, &seq));
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 501, 999, true, false, false, 2, 4));

  autofocus_on_app_activated(&st, 100, 501, true);
  assert(autofocus_on_window_event(&st, 100, 501, 999, true, false, false, 2, 3, &seq));
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 501, 999, true, true, false, 2, 3));

  autofocus_on_app_activated(&st, 100, 501, true);
  assert(autofocus_on_window_event(&st, 100, 501, 999, true, false, false, 2, 3, &seq));
  assert(!autofocus_should_focus_on_settle(&st, seq, 100, 501, 999, true, false, true, 2, 3));
  assert(st.had_window);

  // Space switch before sync re-baselines without arming.
  autofocus_on_space_sync(&st, 100, 501, true);
  assert(!autofocus_on_window_event(&st, 200, 501, 999, true, false, false, 2, 3, &seq));
  assert(st.active_sid == 200 && !st.had_window);
}

static atomic_int g_watch_calls = 0;
static atomic_int g_watch_last_n = -1;
static char g_watch_path[512];
static dispatch_semaphore_t g_watch_sem = NULL;

static void on_test_watch_changed(void) {
  struct ccm_session s[8];
  int n = ccm_load(g_watch_path, s, 8);
  atomic_store(&g_watch_last_n, n);
  atomic_fetch_add(&g_watch_calls, 1);
  if (g_watch_sem) dispatch_semaphore_signal(g_watch_sem);
}

static void write_atomic_file(const char* dir, const char* path, const char* body) {
  char tmp[512];
  snprintf(tmp, sizeof(tmp), "%s/status.tmp", dir);
  FILE* f = fopen(tmp, "w");
  assert(f != NULL);
  assert(fputs(body, f) >= 0);
  assert(fclose(f) == 0);
  assert(rename(tmp, path) == 0);
}

static bool wait_for_watch_n(int want_n, int min_calls) {
  for (int i = 0; i < 40; i++) {
    if (atomic_load(&g_watch_calls) >= min_calls && atomic_load(&g_watch_last_n) == want_n)
      return true;
    dispatch_semaphore_wait(g_watch_sem,
                            dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC));
  }
  return atomic_load(&g_watch_calls) >= min_calls && atomic_load(&g_watch_last_n) == want_n;
}

static void test_ccm_watch(void) {
  char dir_tmpl[] = "/tmp/spacesd_test_ccm_watch_XXXXXX";
  assert(mkdtemp(dir_tmpl) != NULL);
  snprintf(g_watch_path, sizeof(g_watch_path), "%s/session-status.json", dir_tmpl);

  const char* one_unread =
      "{\"sessions\":{\"a\":{\"state\":\"unread\",\"window\":101}}}";
  const char* two_active =
      "{\"sessions\":{\"a\":{\"state\":\"running\",\"window\":101},"
      "\"b\":{\"state\":\"background\",\"background\":true,\"window\":202}}}";
  const char* all_idle =
      "{\"sessions\":{\"a\":{\"state\":\"idle\",\"window\":101}}}";

  write_atomic_file(dir_tmpl, g_watch_path, one_unread);

  atomic_store(&g_watch_calls, 0);
  atomic_store(&g_watch_last_n, -1);
  g_watch_sem = dispatch_semaphore_create(0);
  dispatch_queue_t q = dispatch_queue_create("dev.zilly.spacesd.test.ccm", DISPATCH_QUEUE_SERIAL);
  dispatch_sync(q, ^{ ccm_watch_on(g_watch_path, q, on_test_watch_changed); });

  // Rapid burst of atomic renames must not wedge the watcher on an unlinked inode.
  for (int i = 0; i < 30; i++) {
    write_atomic_file(dir_tmpl, g_watch_path, (i % 2 == 0) ? two_active : one_unread);
    usleep(500);
  }
  write_atomic_file(dir_tmpl, g_watch_path, two_active);
  assert(wait_for_watch_n(2, 1));

  // A subsequent atomic rename after the burst still triggers and clears unread/active states.
  int before = atomic_load(&g_watch_calls);
  write_atomic_file(dir_tmpl, g_watch_path, all_idle);
  assert(wait_for_watch_n(0, before + 1));

  // Unrelated sibling writes in the watched directory must not trigger spurious reloads.
  int after_idle = atomic_load(&g_watch_calls);
  char sibling[512];
  snprintf(sibling, sizeof(sibling), "%s/viewed.json", dir_tmpl);
  write_atomic_file(dir_tmpl, sibling, "{\"x\":1}");
  usleep(120000);
  assert(atomic_load(&g_watch_calls) == after_idle);

  // Unlink followed by atomic recreate delivers both transitions.
  write_atomic_file(dir_tmpl, g_watch_path, one_unread);
  assert(wait_for_watch_n(1, after_idle + 1));
  int before_del = atomic_load(&g_watch_calls);
  assert(unlink(g_watch_path) == 0);
  assert(wait_for_watch_n(0, before_del + 1));
  int before_recreate = atomic_load(&g_watch_calls);
  write_atomic_file(dir_tmpl, g_watch_path, two_active);
  assert(wait_for_watch_n(2, before_recreate + 1));

  // In-place overwrite without rename is also detected via the file vnode watch.
  int before_inplace = atomic_load(&g_watch_calls);
  FILE* f = fopen(g_watch_path, "w");
  assert(f != NULL);
  assert(fputs(one_unread, f) >= 0);
  assert(fclose(f) == 0);
  assert(wait_for_watch_n(1, before_inplace + 1));

  // Unwatch + re-watch on a missing file followed by ccm_poll() recovers cleanly.
  dispatch_sync(q, ^{ ccm_unwatch(); });
  assert(unlink(g_watch_path) == 0);
  atomic_store(&g_watch_calls, 0);
  atomic_store(&g_watch_last_n, -1);
  dispatch_sync(q, ^{ ccm_watch_on(g_watch_path, q, on_test_watch_changed); });
  write_atomic_file(dir_tmpl, g_watch_path, two_active);
  dispatch_sync(q, ^{ ccm_poll(); });
  assert(atomic_load(&g_watch_calls) >= 1 && atomic_load(&g_watch_last_n) == 2);

  dispatch_sync(q, ^{ ccm_unwatch(); });
  dispatch_release(q);
  dispatch_release(g_watch_sem);
  g_watch_sem = NULL;
  unlink(g_watch_path);
  unlink(sibling);
  rmdir(dir_tmpl);
}

static void test_proc(void) {
  char self[PROC_PIDPATHINFO_MAXSIZE];
  assert(proc_pidpath(getpid(), self, sizeof(self)) > 0);
  assert(proc_pid_for_executable(self) == getpid());
  assert(proc_pid_for_executable("/nonexistent/bin") == 0);
  assert(proc_pid_for_executable("") == 0);
}

static void assert_file_is(const char* path, const char* want) {
  size_t len = 0;
  char* got = read_fixture(path, &len);
  assert(strcmp(got, want) == 0);
  free(got);
}

static void test_file_replace(void) {
  char dir[] = "/tmp/spacesd-file-test-XXXXXX";
  assert(mkdtemp(dir) != NULL);
  char path[64], tmp[72], missing[72];
  snprintf(path, sizeof(path), "%s/names", dir);
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  snprintf(missing, sizeof(missing), "%s/none/names", dir);

  assert(file_replace(path, "U1=ccm\n"));
  assert(file_replace(path, "U1=ccm\nU2=spike\n"));
  assert_file_is(path, "U1=ccm\nU2=spike\n");
  assert(!file_replace(missing, "x\n") && errno == ENOENT);

  // A zero file-size limit fails the writes the way a full disk does.
  struct rlimit old, none;
  assert(getrlimit(RLIMIT_FSIZE, &old) == 0);
  none = old;
  none.rlim_cur = 0;
  void (*old_xfsz)(int) = signal(SIGXFSZ, SIG_IGN);
  assert(setrlimit(RLIMIT_FSIZE, &none) == 0);
  bool ok = file_replace(path, "U3=third\n");
  int err = errno;
  assert(setrlimit(RLIMIT_FSIZE, &old) == 0);
  signal(SIGXFSZ, old_xfsz);
  assert(!ok && err == EFBIG);
  assert_file_is(path, "U1=ccm\nU2=spike\n");
  assert(access(tmp, F_OK) != 0);

  unlink(path);
  rmdir(dir);
}

int main(void) {
  test_file_replace();
  test_names();
  test_yabai_frame();
  test_yabai_hang();
  test_yabai_json();
  test_bar_builder();
  test_model();
  test_autofocus_model();
  test_ccm();
  test_ccm_watch();
  test_papp_and_colors();
  test_config();
  test_proc();
  printf("all tests passed\n");
  return 0;
}
