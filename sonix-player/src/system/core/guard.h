#ifndef GUARD_H
#define GUARD_H

#include <stdint.h>

// Staying alive: the player's exit reboots the device (sonix_launch), so a
// crash has to leave its trace in the log, and a hang has to be named. See
// guard.c.

// Ignores SIGPIPE; logs registers, stack and crumbs on a fault; logs who sent
// SIGTERM and the like.
void install_signal_guards(void);

// The interface watchdog: a thread that dumps every thread's state when the
// main loop stops incrementing ui_heartbeat, or a play request sits unclaimed.
extern volatile uint32_t ui_heartbeat;
void watchdog_start(void);

#ifndef HOST_BUILD
// Two lines of process and system memory state, tagged with `when`.
void report_memory(const char *when);
// Pins the code in RAM, up to etext in the player's own mapping.
void lock_code_pages(void);
// The same, on an idle thread of its own, then report_memory("code locked").
void lock_code_pages_in_background(void);
// Writes /proc/self/oom_score_adj.
void set_oom_priority(const char *value);
#endif

#endif /* GUARD_H */
