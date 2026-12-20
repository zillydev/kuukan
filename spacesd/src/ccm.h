// ccm.h — claude-code-manager session-status ingestion.
// File: ~/.config/claude-code-manager/session-status.json, replaced by rename.
// Tracks waiting, unread, running, and background states per host window.
#pragma once
#include <dispatch/dispatch.h>
#include <stdint.h>

struct ccm_session {
  uint32_t wid;    // CG window id — same id space as SLSWindowIteratorGetWindowID
  int waiting;     // 1 if state == "waiting"
  int unread;      // 1 if state == "unread"
  int running;     // 1 if state == "running"
  int background;  // 1 if state == "background" or background == true
};

// Parses path; returns session count (windowless/neutral sessions excluded),
// 0 on missing/malformed file. Never fatal.
int ccm_load(const char* path, struct ccm_session* out, int max);

// Watches path via permanent parent-directory + target-file vnode sources on the
// main queue (debounced 30ms), ignoring unrelated sibling writes via stat signature.
void ccm_watch(const char* path, void (*changed)(void));

// Queue-parameterized entry point and teardown for unit tests.
void ccm_watch_on(const char* path, dispatch_queue_t queue, void (*changed)(void));
void ccm_unwatch(void);

// Re-verifies stat signature and watcher inodes, invoking changed() if the file moved.
void ccm_poll(void);

// Syncs tracked stat signature and re-arms drifted watchers before an external ccm_load().
void ccm_sync(void);
