#include "runprog.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "src/system/core/logging.h"

// The child's side: the log for output, /dev/null for input, then the program.
static void child_exec(const char *const argv[], bool own_session) {
	logging_child_stdio();
	int devnull = open("/dev/null", O_RDONLY);
	if (devnull >= 0) {
		dup2(devnull, STDIN_FILENO);
		if (devnull != STDIN_FILENO) {
			close(devnull);
		}
	}
	// Normal priority, whatever the thread that started it runs at. The
	// threads that start programs run in the background (SCHED_IDLE or nice
	// 10), and a child inherits that: wpa_supplicant, udhcpc, dmrd and
	// shairport would get the core only when the interface leaves it idle.
	// HiBy's sys_server started them all at normal priority.
	struct sched_param normal;
	memset(&normal, 0, sizeof(normal));
	sched_setscheduler(0, SCHED_OTHER, &normal);
	setpriority(PRIO_PROCESS, 0, 0);
	if (own_session) {
		// Not in the player's session: a daemon outlives its starter and
		// must not take the player's signals.
		setsid();
	}
	execvp(argv[0], (char *const *)argv);
	fprintf(stderr, "runprog: cannot run %s\n", argv[0]);
	_exit(127);
}

static pid_t start(const char *const argv[], bool own_session) {
	if (!argv || !argv[0]) {
		return -1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(stderr, "runprog: fork for %s failed\n", argv[0]);
		return -1;
	}
	if (pid == 0) {
		child_exec(argv, own_session);
	}
	return pid;
}

int runprog_wait(const char *const argv[]) {
	pid_t pid = start(argv, false);
	if (pid < 0) {
		return -1;
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			return -1;
		}
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

pid_t runprog_start(const char *const argv[]) { return start(argv, true); }

bool runprog_running(pid_t pid) {
	if (pid <= 0) {
		return false;
	}
	int status;
	pid_t got = waitpid(pid, &status, WNOHANG);
	return got == 0;
}

static void sleep_ms(int ms) {
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
	}
}

void runprog_stop(pid_t pid, int grace_ms) {
	if (pid <= 0 || !runprog_running(pid)) {
		return;
	}
	kill(pid, SIGTERM);
	for (int waited = 0; waited < grace_ms; waited += 50) {
		if (!runprog_running(pid)) {
			return;
		}
		sleep_ms(50);
	}
	fprintf(stderr, "runprog: %d did not end within %d ms; killing it\n", (int)pid, grace_ms);
	kill(pid, SIGKILL);
	int status;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
}
