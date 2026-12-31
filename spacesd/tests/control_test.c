// Sends commands through the real control socket and main queue while a fake handle_command hangs or takes its time.
#include <CoreFoundation/CoreFoundation.h>
#include <assert.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../src/actions.h"
#include "../src/control.h"
#include "../src/state.h"

char g_sock_path[512];
void logln(const char* fmt, ...) {}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static uint64_t v_ms = 1000000;
static int v_arrivals;   // the server reads the clock off the main queue once per connection
static bool v_hung;      // handle_command does not return
static int v_running;    // calls of handle_command begun
static int v_takes_ms;   // how long each command takes
static char v_ran[256];  // the commands that ran, in order

uint64_t test_clock(clockid_t clock) {
  pthread_mutex_lock(&lock);
  if (!pthread_main_np()) { v_arrivals++; pthread_cond_broadcast(&changed); }
  uint64_t ns = v_ms * NSEC_PER_MSEC;
  pthread_mutex_unlock(&lock);
  return ns;
}

void handle_command(int argc, char** argv, char* reply, size_t rsz) {
  assert(pthread_main_np() && argc >= 1);
  pthread_mutex_lock(&lock);
  strlcat(v_ran, argv[0], sizeof(v_ran));
  strlcat(v_ran, " ", sizeof(v_ran));
  v_running++;
  pthread_cond_broadcast(&changed);
  while (v_hung) pthread_cond_wait(&changed, &lock);
  v_ms += (uint64_t)v_takes_ms;
  pthread_mutex_unlock(&lock);
  snprintf(reply, rsz, "ok");
}

static void await(const int* count, int want) {
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += 10;
  pthread_mutex_lock(&lock);
  while (*count < want)
    if (pthread_cond_timedwait(&changed, &lock, &until) != 0) {
      fprintf(stderr, "FAIL  control: %s\n", count == &v_arrivals ? "a request was not read while a command hung"
                                                                  : "a command did not run");
      abort();
    }
  pthread_mutex_unlock(&lock);
}

static void set_hung(bool hung) {
  pthread_mutex_lock(&lock);
  v_hung = hung;
  if (hung) v_ran[0] = '\0';
  pthread_cond_broadcast(&changed);
  pthread_mutex_unlock(&lock);
}

static void pass_ms(uint64_t ms) {
  pthread_mutex_lock(&lock);
  v_ms += ms;
  pthread_mutex_unlock(&lock);
}

struct press { pthread_t thread; const char* name; char reply[256]; };

static void* press_main(void* arg) {
  struct press* p = arg;
  assert(control_request(1, &p->name, p->reply, sizeof(p->reply)));
  return NULL;
}

// Returns once the server has the connection, so presses arrive in order.
static void press(struct press* p, const char* name) {
  pthread_mutex_lock(&lock);
  int before = v_arrivals;
  pthread_mutex_unlock(&lock);
  p->name = name;
  assert(pthread_create(&p->thread, NULL, press_main, p) == 0);
  await(&v_arrivals, before + 1);
}

static void hang_on(struct press* p, const char* name) {
  set_hung(true);
  int before = v_running;
  press(p, name);
  await(&v_running, before + 1);
}

static void expect_reply(struct press* p, const char* want) {
  assert(pthread_join(p->thread, NULL) == 0);
  if (strncmp(p->reply, want, strlen(want)) == 0) return;
  fprintf(stderr, "FAIL  control: %s answered '%s', expected '%s'\n", p->name, p->reply, want);
  abort();
}

static void expect_ran(const char* want) {
  if (strcmp(v_ran, want) == 0) return;
  fprintf(stderr, "FAIL  control: ran '%s', expected '%s'\n", v_ran, want);
  abort();
}

static void test_hang(void) {
  struct press p[9], fresh;
  hang_on(&p[0], "destroy");
  const char* queued[] = {"destroy", "send", "repaint", "destroy", "status", "destroy"};
  for (int i = 0; i < 6; i++) press(&p[i + 1], queued[i]);
  pass_ms(5000);
  press(&p[7], "destroy");
  press(&p[8], "destroy");
  pass_ms(200);
  set_hung(false);
  const char* want[] = {"ok", "err: dropped", "err: dropped", "ok", "err: dropped", "ok", "err: dropped",
                        "err: dropped", "err: dropped"};
  for (int i = 0; i < 9; i++) expect_reply(&p[i], want[i]);
  press(&fresh, "focus");
  expect_reply(&fresh, "ok");
  expect_ran("destroy repaint status focus ");
  press(&fresh, "destroy");
  expect_reply(&fresh, "ok");
  expect_ran("destroy repaint status focus destroy ");
  printf("ok    control: presses made during a hang are dropped, late ones too; repaints and later presses run\n");
}

static void test_burst(void) {
  struct press p[6];
  v_takes_ms = 500;
  hang_on(&p[0], "destroy");
  for (int i = 1; i < 6; i++) press(&p[i], "destroy");
  set_hung(false);
  for (int i = 0; i < 6; i++) expect_reply(&p[i], "ok");
  expect_ran("destroy destroy destroy destroy destroy destroy ");
  v_takes_ms = 0;
  printf("ok    control: a quick burst runs in full behind commands that take their normal time\n");
}

static void test_flood(void) {
  struct press p[8], over, status;
  hang_on(&p[0], "destroy");
  for (int i = 1; i < 8; i++) press(&p[i], "destroy");
  press(&over, "destroy");
  expect_reply(&over, "err: dropped, too many");
  press(&status, "status");
  pass_ms(5000);
  set_hung(false);
  expect_reply(&p[0], "ok");
  for (int i = 1; i < 8; i++) expect_reply(&p[i], "err: dropped, spacesd was busy");
  expect_reply(&status, "ok");
  expect_ran("destroy status ");
  printf("ok    control: a held key cannot pile up requests, and is refused at once\n");
}

static void test_bad_clients(void) {
  int silent = socket(AF_UNIX, SOCK_STREAM, 0), wrong = socket(AF_UNIX, SOCK_STREAM, 0);
  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  assert(connect(silent, (struct sockaddr*)&addr, sizeof(addr)) == 0);
  assert(connect(wrong, (struct sockaddr*)&addr, sizeof(addr)) == 0);
  int len = 1 << 20;
  assert(send(wrong, &len, sizeof(len), 0) == sizeof(len));
  struct press p;
  press(&p, "status");
  expect_reply(&p, "ok");
  char c;
  assert(recv(silent, &c, 1, 0) == 0 && recv(wrong, &c, 1, 0) == 0);
  close(silent);
  close(wrong);
  printf("ok    control: a client that sends nothing, or a bad length, is closed and the next one served\n");
}

static int open_fds(void) {
  int n = 0;
  for (int fd = 0; fd < 1024; fd++) n += fcntl(fd, F_GETFD) != -1;
  return n;
}

static void* run_tests(void* dir) {
  assert(control_daemon_running());
  await(&v_arrivals, 1);
  struct press p;
  press(&p, "status");
  expect_reply(&p, "ok");
  int fds = open_fds();
  test_hang();
  test_burst();
  test_flood();
  test_bad_clients();
  assert(open_fds() == fds);
  unlink(g_sock_path);
  rmdir(dir);
  printf("all control tests passed\n");
  exit(0);
}

int main(void) {
  static char dir[] = "/tmp/spacesd-control.XXXXXX";
  assert(mkdtemp(dir));
  snprintf(g_sock_path, sizeof(g_sock_path), "%s/sock", dir);
  signal(SIGPIPE, SIG_IGN);
  assert(!control_daemon_running());
  control_server_start();
  pthread_t thread;
  assert(pthread_create(&thread, NULL, run_tests, dir) == 0);
  CFRunLoopRun();
}
