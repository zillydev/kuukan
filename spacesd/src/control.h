// control.h — the control socket: the daemon's server and the `spacesd -m` client.
#pragma once
#include <stdbool.h>
#include <stddef.h>

bool control_daemon_running(void);
// Runs each request through handle_command on the main queue.
void control_server_start(void);
// Sends one command and waits for the reply; false, with the reason on stderr, if there is none.
bool control_request(int argc, const char** argv, char* reply, size_t rsz);
