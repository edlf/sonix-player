#ifndef RUNPROG_H
#define RUNPROG_H

#include <stdbool.h>
#include <sys/types.h>

// Running the system's scripts and daemons from the player.
//
// HiBy OS did this through sys_server, a daemon that took text commands on a
// socket and ran them through system(). The player now runs them itself:
// wifi_on.sh and wifi_off.sh, dmrd, shairport_on.sh and shairport_off.sh.
// Arguments go to the program as they are, with no shell in between, so a
// name with a space, a '#' or a quote arrives whole.
//
// The children write to the player's log (logging_child_stdio()) and read
// /dev/null. Nothing is piped back, which matters for scripts: wifi_on.sh
// leaves udhcpc running in the background, and a reader waiting for the end
// of its output would wait for as long as udhcpc lives.
//
// All of these block or fork: not for the interface thread.

// Runs a program and waits for it -- for it alone, not for what it leaves
// running. argv[0] is looked up on the PATH. Returns its exit status, or -1
// when it could not be started or did not exit normally.
int runprog_wait(const char *const argv[]);

// Starts a program that keeps running, in a session of its own, and returns
// its process id, or -1. The caller ends it with runprog_stop(), which also
// collects it.
pid_t runprog_start(const char *const argv[]);

// Whether a program started by runprog_start() is still running. Collects it
// when it has ended, after which the id must not be used again.
bool runprog_running(pid_t pid);

// Sends SIGTERM, waits up to grace_ms for the program to end, then SIGKILL,
// and collects it. Nothing happens for a pid <= 0.
void runprog_stop(pid_t pid, int grace_ms);

#endif /* RUNPROG_H */
