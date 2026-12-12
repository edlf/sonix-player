#include "guard.h"

#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include "src/system/audio/audio.h"
#include "src/system/core/logging.h"
#include "src/system/core/utils.h"
#include "src/system/device/power.h"
#include "src/system/library/library.h"

volatile uint32_t ui_heartbeat;

// ---------------------------------------------------------------------------
// staying alive
//
// sonix_player.sh starts the player through sonix_launch, which does
// `sleep 1; reboot` when it exits (the shell does it on a rootfs without it).
// Whatever the reason -- a clean exit, a failed display init, a segfault, a
// stray SIGPIPE -- the moment this process goes away the device reboots, so a
// bug that would be a crash on a PC is a boot loop here, with no console.
//
// Two rules follow. Nothing may kill the process by default, and no failure
// path may return from main(): it parks instead, which leaves the device up,
// ADB reachable and the log readable.
// ---------------------------------------------------------------------------

// Everything the crash handler writes is also kept here, so the same text can
// be handed to the black box in one go. Static, because a signal handler has
// no business allocating.
static char crash_text[512];
static size_t crash_used;

static void crash_keep(const char *text, size_t len) {
	if (crash_used + len >= sizeof(crash_text)) {
		len = sizeof(crash_text) - 1 - crash_used;
	}
	if (len == 0) {
		return;
	}
	memcpy(crash_text + crash_used, text, len);
	crash_used += len;
}

static void write_raw(const char *text) {
	size_t len = strlen(text);
	ssize_t ignored = write(STDERR_FILENO, text, len);
	(void)ignored;
	crash_keep(text, len);
}

// Writes an unsigned value as hex. Async-signal-safe: no snprintf, no malloc.
static void write_hex(unsigned long value) {
	static const char digits[] = "0123456789abcdef";
	char buf[2 + 2 * sizeof(unsigned long)];
	char *p = buf + sizeof(buf);
	do {
		*--p = digits[value & 0xf];
		value >>= 4;
	} while (value);
	*--p = 'x';
	*--p = '0';
	size_t len = (size_t)(buf + sizeof(buf) - p);
	ssize_t ignored = write(STDERR_FILENO, p, len);
	(void)ignored;
	crash_keep(p, len);
}

// The same as a plain decimal. A pid in hex is a pid nobody can match against
// what `ps` prints, and matching it is the whole point of printing it.
static void write_dec(unsigned long value) {
	char buf[3 * sizeof(unsigned long) + 1];
	char *p = buf + sizeof(buf);
	do {
		*--p = (char)('0' + (value % 10));
		value /= 10;
	} while (value);
	size_t len = (size_t)(buf + sizeof(buf) - p);
	ssize_t ignored = write(STDERR_FILENO, p, len);
	(void)ignored;
	crash_keep(p, len);
}

// ---------------------------------------------------------------------------
// what the machine was holding when it fell over
//
// On this device the kernel reports every user fault with si_code SI_KERNEL
// (0x80) and si_addr zero, so the address that faulted is NOT in the siginfo
// and a logged "fault address: 0x0" is an empty field, not a null pointer. It
// has to be worked out instead: disassemble the instruction at the program
// counter and read the register it used, which means the registers have to be
// in the log.
//
// Same reason for the stack. -O3 with no frame pointer leaves nothing a
// backtrace can walk, but return addresses are still lying in the frames, so
// reading the stack and keeping every word that falls inside the program's own
// code gives the chain of callers back. Both are plain memory reads, which is
// all a signal handler is allowed to do.
// ---------------------------------------------------------------------------

// The program's code, for telling a return address from a number that happens
// to be on the stack. Weak: a toolchain that defines neither simply gets no
// trace rather than a link error.
extern char _ftext[] __attribute__((weak));
extern char __executable_start[] __attribute__((weak));
extern char etext[] __attribute__((weak));

static uintptr_t text_begin(void) {
	if (_ftext) {
		return (uintptr_t)_ftext; // what the MIPS linker calls it
	}
	return (uintptr_t)__executable_start;
}

#if defined(__GLIBC__) && defined(__mips__)
#define CRASH_REGS 32
static const char *const REG_NAMES[CRASH_REGS] = {
	"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",	 "t3", "t4", "t5", "t6", "t7",
	"s0",	"s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0",	 "k1", "gp", "sp", "s8", "ra",
};
static uintptr_t crash_reg(const ucontext_t *uc, int i) { return (uintptr_t)uc->uc_mcontext.gregs[i]; }
static uintptr_t crash_pc(const ucontext_t *uc) { return (uintptr_t)uc->uc_mcontext.pc; }
static uintptr_t crash_sp(const ucontext_t *uc) { return (uintptr_t)uc->uc_mcontext.gregs[29]; }
#elif defined(__GLIBC__) && defined(__x86_64__)
// The host build, so the whole report can be exercised in the simulator and
// not only on a device nobody can attach a debugger to.
//
// The REG_* names live behind _GNU_SOURCE, which this file does not ask for;
// the numbers are fixed by the x86-64 ABI's gregset_t and are only ever used
// here.
#ifndef REG_RSP
#define REG_RSP 15
#define REG_RIP 16
#endif
#define CRASH_REGS 16
static const char *const REG_NAMES[CRASH_REGS] = {
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "rdi", "rsi", "rbp", "rbx", "rdx", "rax", "rcx", "rsp",
};
static uintptr_t crash_reg(const ucontext_t *uc, int i) { return (uintptr_t)uc->uc_mcontext.gregs[i]; }
static uintptr_t crash_pc(const ucontext_t *uc) { return (uintptr_t)uc->uc_mcontext.gregs[REG_RIP]; }
static uintptr_t crash_sp(const ucontext_t *uc) { return (uintptr_t)uc->uc_mcontext.gregs[REG_RSP]; }
#endif

#ifdef CRASH_REGS
// Four to a line, named, because a column of bare numbers is unreadable and the
// name is what says which one the faulting instruction was using.
static void write_registers(const ucontext_t *uc) {
	for (int i = 0; i < CRASH_REGS; i++) {
		write_raw((i % 4) == 0 ? "*** " : "  ");
		write_raw(REG_NAMES[i]);
		write_raw("=");
		write_hex(crash_reg(uc, i));
		if ((i % 4) == 3) {
			write_raw("\n");
		}
	}
}

// Where the stack pointer sits between the two ends of the stack. A fault on a
// store to sp with a handful of bytes left below it is a stack overflow and
// needs no further explanation; a fault with megabytes to spare is something
// else entirely, and knowing which is which is the difference between looking
// for the right bug and looking for the wrong one.
static void write_stack_room(uintptr_t sp) {
	uintptr_t low = 0, high = 0;
	write_raw("*** sp: ");
	write_hex(sp);
	if (!thread_stack_bounds(&low, &high)) {
		write_raw("  (stack bounds unknown on this thread)\n");
		return;
	}
	write_raw("  stack ");
	write_hex(low);
	write_raw("..");
	write_hex(high);
	if (sp < low || sp >= high) {
		write_raw("  OUTSIDE ITS STACK\n");
		return;
	}
	write_raw("  room left ");
	write_dec((unsigned long)(sp - low));
	write_raw(" bytes, used ");
	write_dec((unsigned long)(high - sp));
	write_raw("\n");
}

// The first CRASH_TRACE_MAX words still on the stack that point into the
// program's own code. Not a backtrace -- there is no unwinding here and dead
// frames leave stale addresses behind -- but running them through addr2line
// names the functions that were on the way in.
#define CRASH_TRACE_MAX 24

static void write_stack_trace(uintptr_t sp) {
	uintptr_t low = 0, high = 0;
	uintptr_t code_begin = text_begin();
	uintptr_t code_end = (uintptr_t)etext;

	// Only within bounds that are known: reading past the end of a stack would
	// fault a second time, inside the handler, and the log would say nothing at
	// all -- which is the one failure this whole function exists to prevent.
	if (!code_begin || !code_end || code_begin >= code_end) {
		return;
	}
	if (!thread_stack_bounds(&low, &high) || sp < low || sp >= high) {
		return;
	}

	write_raw("*** on the stack, addr2line these:\n*** ");
	int shown = 0;
	for (uintptr_t at = sp; at + sizeof(uintptr_t) <= high && shown < CRASH_TRACE_MAX;
		 at += sizeof(uintptr_t)) {
		uintptr_t word;
		memcpy(&word, (const void *)at, sizeof(word));
		if (word < code_begin || word >= code_end) {
			continue;
		}
		write_hex(word);
		shown++;
		write_raw((shown % 6) == 0 ? "\n*** " : " ");
	}
	write_raw("\n");
}
#endif

// The three breadcrumbs, whichever of them has something to say. They cost
// nothing when empty, and together they are what says which file the player
// had in hand when it fell over.
static void write_crumbs(void) {
	static const struct {
		const char *label;
		const char *(*read)(void);
	} CRUMBS[] = {
		{"*** last file the player touched: ", crumb_get},
		{"*** track: ", crumb_track},
		{"*** decoding the artwork of: ", crumb_artwork},
	};

	for (size_t i = 0; i < sizeof(CRUMBS) / sizeof(CRUMBS[0]); i++) {
		const char *what = CRUMBS[i].read();
		if (what && what[0]) {
			write_raw(CRUMBS[i].label);
			write_raw(what);
			write_raw("\n");
		}
	}
}

// Runs on SIGSEGV and friends. Only async-signal-safe calls here: write(2) to
// the log, then park. Deliberately does not re-raise, because dying is what
// causes the reboot.
//
// With the program counter in the log,
//   mipsel-rockbox-linux-gnu-addr2line -f -e sonix_player 0x...
// names the function and the line.
static void crash_handler(int sig, siginfo_t *info, void *context) {
	const char *name = "signal";
	switch (sig) {
	case SIGSEGV:
		name = "SIGSEGV (bad memory access)";
		break;
	case SIGBUS:
		name = "SIGBUS (misaligned or bad address)";
		break;
	case SIGILL:
		name = "SIGILL (illegal instruction)";
		break;
	case SIGFPE:
		name = "SIGFPE (arithmetic error)";
		break;
	case SIGABRT:
		name = "SIGABRT (abort)";
		break;
	default:
		break;
	}

	write_raw("\n*** sonix_player crashed: ");
	write_raw(name);
	write_raw(" ***\n");

	if (info) {
		write_raw("*** fault address: ");
		write_hex((unsigned long)info->si_addr);
		write_raw("  code: ");
		write_hex((unsigned long)info->si_code);
		write_raw("\n");
	}

#ifdef CRASH_REGS
	if (context) {
		const ucontext_t *uc = (const ucontext_t *)context;
		uintptr_t sp = crash_sp(uc);

		write_raw("*** pc: ");
		write_hex(crash_pc(uc));
#if defined(__mips__)
		write_raw("  ra: ");
		write_hex(crash_reg(uc, 31));
#endif
		write_raw("\n*** addr2line -f -C -i -e sonix_player <pc> <ra>\n");

		// The stack first: it is the one question with a yes-or-no answer, and
		// it decides whether the registers below are even worth reading.
		write_stack_room(sp);
		write_registers(uc);
		write_stack_trace(sp);
	}
#else
	(void)context;
#endif

	write_crumbs();

	// Ask the scan to stop. Two stores to a bool, which is all this call is, so
	// it is safe from here -- and without it the scan thread keeps naming files
	// and the report ends up buried in the middle of the log.
	library_scan_stop();

	write_raw("*** staying alive so the device does not reboot; kill it over ADB to exit ***\n");

	// The log lives on the microSD and the card is never unmounted on the way
	// out, so a device whose power is pulled while frozen loses whatever the
	// kernel had not written back. fsync + sync put the crash block on the
	// card before anything else happens. Both are async-signal-safe.
	fsync(STDERR_FILENO);
	sync();

	// The charger back on. The player is about to sit here doing nothing, and
	// if it went down holding the charge limit the battery would never fill
	// again -- the charger driver keeps that bit until the next boot. One write
	// to one sysfs node, which is safe enough to do from here.
	power_charging_release();

	for (;;) {
		pause();
	}
}
#ifndef HOST_BUILD
// A couple of lines of process and system memory state. The same ones the
// watchdog prints when the interface locks up, but said once at boot so two
// boots can be compared.
void report_memory(const char *when) {
	// For the process: VmSize is how much is mapped, VmRSS how much is really
	// in RAM, VmLck how much is pinned there and cannot be freed. VmLck is the
	// line that counts: it should be the code and nothing else.
	FILE *st = fopen("/proc/self/status", "r");
	if (st) {
		char line[128];
		while (fgets(line, sizeof(line), st)) {
			if (strncmp(line, "VmSize:", 7) == 0 || strncmp(line, "VmRSS:", 6) == 0 ||
				strncmp(line, "VmLck:", 6) == 0) {
				fprintf(stderr, "memory (%s): %s", when, line);
			}
		}
		fclose(st);
	}

	FILE *mi = fopen("/proc/meminfo", "r");
	if (mi) {
		char line[128];
		while (fgets(line, sizeof(line), mi)) {
			if (strncmp(line, "MemTotal:", 9) == 0 || strncmp(line, "MemFree:", 8) == 0 ||
				strncmp(line, "MemAvailable:", 13) == 0) {
				fprintf(stderr, "memory (%s): %s", when, line);
			}
		}
		fclose(mi);
	}
}


// Pins the executable pages -- the player's and the libraries' -- in RAM, and
// nothing else.
//
// Under memory pressure the kernel evicts clean code pages; the playback
// thread then page-faults in the middle of a FLAC frame with the card busy on
// a cover, stalls for seconds, and the starved audio stream dies with EIO. A
// fault in an icon only delays a redraw, so everything that is not code is
// left to the kernel: mlockall(MCL_CURRENT) would hold the untouched .bss and
// megabytes of icons in RAM at full price, on a machine with fifty-five.
//
// "Holds code" means executable AND NOT WRITABLE. The x alone is not enough:
// an ELF carrying no PT_GNU_STACK segment, or one marked executable, gets
// READ_IMPLIES_EXEC, and from then on the data segment, the .bss, the heap and
// the stack all come out of /proc/self/maps as "rwxp". Code is never writable,
// so the test is "r-x". The writable-and-executable bytes are counted and
// reported rather than silently dropped, because their being anything other
// than zero is what says this process runs under that flag.
//
// The map cannot tell code from read-only data either: this binary uses the
// classic two-segment layout, and the R E LOAD carries
//
//     .init .text .MIPS.stubs .fini .rodata .eh_frame_hdr .eh_frame
//
// in a single mapping. The linker places `etext` between .fini and .rodata, so
// the one mapping that holds this very function is locked only as far as
// etext and the read-only tail behind it is left to the kernel. Every other
// mapping, libraries included, is pinned whole: reading the marker wrong must
// cost protection, never correctness.
//
// If /proc/self/maps cannot be read, mlockall(MCL_CURRENT) is the fallback --
// pinning too much costs memory, never correctness.

// etext, the first address past the code, is the linker's: declared weak with
// the crash handler's symbols above. Were it missing, the whole mapping would be
// pinned, which costs memory and nothing else.

void lock_code_pages(void) {
	FILE *maps = fopen("/proc/self/maps", "r");
	if (!maps) {
		// Not mlockall(MCL_CURRENT): by the time this runs the fonts and the
		// databases are mapped too, and pinning those runs the device out of
		// memory.
		perror("memory: /proc/self/maps");
		return;
	}

	char exe[256];
	ssize_t exe_len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	exe[exe_len > 0 ? exe_len : 0] = '\0';

	long page_size = sysconf(_SC_PAGESIZE);
	unsigned long page = page_size > 0 ? (unsigned long)page_size : 4096u;
	unsigned long code_end = (unsigned long)etext;
	unsigned long here = (unsigned long)&lock_code_pages;

	char line[512];
	unsigned long locked = 0;
	unsigned long writable = 0;
	unsigned long readonly = 0;
	unsigned long not_code = 0;
	int regions = 0;
	int refused = 0;

	while (fgets(line, sizeof(line), maps)) {
		unsigned long start = 0;
		unsigned long end = 0;
		char perms[8] = "";
		int path_at = 0;
		if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %n", &start, &end, perms, &path_at) != 3 || end <= start) {
			continue;
		}
		if (perms[2] != 'x') {
			continue;
		}
		// Only the player's own file and the shared libraries. Under
		// READ_IMPLIES_EXEC every read-only file mapping wears the x as well:
		// the fonts FreeType maps (megabytes of CJK glyphs), the databases.
		// At start-up only code was mapped; by the time the background thread
		// gets here everything else is, and pinning it all ran the player out
		// of memory.
		const char *path = path_at > 0 ? line + path_at : "";
		char *nl = strchr(line, '\n');
		if (nl) {
			*nl = '\0';
		}
		const char *base = strrchr(path, '/');
		base = base ? base + 1 : path;
		bool is_exe = exe[0] && strcmp(path, exe) == 0;
		bool is_lib = strstr(base, ".so") != NULL;
		if (!is_exe && !is_lib) {
			not_code += end - start;
			continue;
		}
		// Executable and writable: data wearing the x this process gives to
		// everything readable. See the note above.
		if (perms[1] == 'w') {
			writable += end - start;
			continue;
		}

		unsigned long stop = end;
		// The player's own mapping, and the marker inside it: everything past
		// etext is .rodata and the unwind tables.
		if (here >= start && here < end && code_end > start && code_end < end) {
			stop = (code_end + page - 1) & ~(page - 1);
			if (stop > end) {
				stop = end;
			}
			readonly += end - stop;
		}

		if (mlock((void *)start, (size_t)(stop - start)) == 0) {
			locked += stop - start;
			regions++;
		} else {
			// The kernel keeps a few mappings of its own that cannot be
			// locked; they are not the player's code.
			refused++;
		}
	}
	fclose(maps);

	fprintf(stderr,
			"memory: %d code regions locked in RAM (%lu kB), %d refused, "
			"left %lu kB writable, %lu kB read-only and %lu kB of other files\n",
			regions, locked / 1024, refused, writable / 1024, readonly / 1024, not_code / 1024);
}

// Reading 16 MB of code off the squashfs takes a second at boot, and done
// first thing it held the interface back by that second. On its own idle
// thread it runs while the interface waits in poll(): mlock() pins pages for
// the whole process, whichever thread asks. Until it has gone through, code
// faults in on demand as it would with no locking at all.
static void *code_lock_thread(void *arg) {
	(void)arg;
	thread_be_background("codelock");
	lock_code_pages();
	report_memory("code locked");
	return NULL;
}

void lock_code_pages_in_background(void) {
	pthread_t thread;
	if (pthread_create(&thread, NULL, code_lock_thread, NULL) == 0) {
		pthread_detach(thread);
	} else {
		lock_code_pages();
	}
}

// Tells the kernel who to kill when memory runs out. The player is the last
// thing that should go, because killing it reboots the device. The flip side
// of being this protected is that the player must never ask for more memory
// than the device can give -- see the decode budget in cover.c, which keeps a
// big cover from turning this protection into a thrashing kernel.
void set_oom_priority(const char *value) {
	FILE *f = fopen("/proc/self/oom_score_adj", "w");
	if (!f) {
		return;
	}
	fputs(value, f);
	fclose(f);
}
#endif

// ---------------------------------------------------------------------------
// the interface watchdog
//
// If the interface thread ever stops turning the event loop, the device looks
// frozen and the log says nothing. This thread watches a heartbeat the main
// loop increments; when it stalls for a few seconds, every thread's name,
// state and kernel wait channel goes to the log, which names the stuck thread
// and the exact kernel call it is stuck in.
// ---------------------------------------------------------------------------


#define WATCHDOG_STALL_SECONDS 5

// And how long a play request may sit unclaimed before the same dump is taken
// for the playback thread. Generous: opening a device can legitimately take a
// couple of seconds against a card that is still tearing the last stream down,
// and a track that is starting has already cleared the request by then.
#define WATCHDOG_PLAY_STALL_MS 10000

static void watchdog_dump_threads(void) {
	// Memory first: a stall with MemAvailable on the floor is the kernel
	// thrashing, not a bug in any one thread. Dirty and Writeback are pages
	// waiting to reach the card, so when those are most of what is missing the
	// card is the bottleneck and nobody has allocated anything. VmRSS answers
	// the other half -- whether the player itself has grown.
	FILE *mi = fopen("/proc/meminfo", "r");
	if (mi) {
		char line[128];
		while (fgets(line, sizeof(line), mi)) {
			if (strncmp(line, "MemFree:", 8) == 0 || strncmp(line, "MemAvailable:", 13) == 0 ||
				strncmp(line, "Dirty:", 6) == 0 || strncmp(line, "Writeback:", 10) == 0) {
				fprintf(stderr, "watchdog:   %s", line);
			}
		}
		fclose(mi);
	}

	FILE *st = fopen("/proc/self/status", "r");
	if (st) {
		char line[128];
		while (fgets(line, sizeof(line), st)) {
			if (strncmp(line, "VmRSS:", 6) == 0 || strncmp(line, "Threads:", 8) == 0) {
				fprintf(stderr, "watchdog:   %s", line);
			}
		}
		fclose(st);
	}

	const char *doing = crumb_get();
	if (doing && doing[0]) {
		fprintf(stderr, "watchdog:   last file: %s\n", doing);
	}
	if (crumb_track()[0]) {
		fprintf(stderr, "watchdog:   track: %s\n", crumb_track());
	}
	if (crumb_artwork()[0]) {
		fprintf(stderr, "watchdog:   decoding artwork of: %s\n", crumb_artwork());
	}

	DIR *tasks = opendir("/proc/self/task");
	if (!tasks) {
		return;
	}

	struct dirent *de;
	while ((de = readdir(tasks)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}

		char path[96], comm[32] = "?", state = '?', wchan[128] = "?";

		// Task ids are small integers, so the explicit precision only bounds a
		// case that cannot happen, and keeps the compiler quiet about it.
		snprintf(path, sizeof(path), "/proc/self/task/%.32s/comm", de->d_name);
		FILE *f = fopen(path, "r");
		if (f) {
			if (fgets(comm, sizeof(comm), f)) {
				comm[strcspn(comm, "\n")] = '\0';
			}
			fclose(f);
		}

		snprintf(path, sizeof(path), "/proc/self/task/%.32s/stat", de->d_name);
		f = fopen(path, "r");
		if (f) {
			// pid (comm) state ... -- the comm can hold spaces, so find the
			// closing parenthesis rather than trusting scanf.
			char line[256];
			if (fgets(line, sizeof(line), f)) {
				char *close = strrchr(line, ')');
				if (close && close[1] == ' ') {
					state = close[2];
				}
			}
			fclose(f);
		}

		snprintf(path, sizeof(path), "/proc/self/task/%.32s/wchan", de->d_name);
		f = fopen(path, "r");
		if (f) {
			size_t n = fread(wchan, 1, sizeof(wchan) - 1, f);
			wchan[n] = '\0';
			fclose(f);
		}

		fprintf(stderr, "watchdog:   tid %s (%s) state=%c wchan=%s\n", de->d_name, comm, state, wchan);
	}
	closedir(tasks);
	fflush(stderr);
}

static void *watchdog_thread(void *arg) {
	(void)arg;

	// Above the playback thread, which runs SCHED_RR at 10.
	//
	// The whole point of this thread is to report a device that has stopped
	// answering, and the way it stops answering on one core is a real-time
	// thread that never blocks. At normal priority the watchdog is exactly as
	// starved as the interface it is meant to report on -- which is why a freeze
	// can leave a log with nothing in it at all. It sleeps a second at a time
	// and then reads a few files, so it cannot take anything from the audio.
	thread_be_realtime("watchdog", 20);

	uint32_t last = ui_heartbeat;
	unsigned last_turns = audio_loop_turns();
	int stalled_for = 0;
	bool dumped = false;

	// The other thread worth watching. A stalled interface is obvious to the
	// person holding the device; a stalled playback thread is not -- the
	// interface answers, the track is logged as requested, and no sound comes
	// out, from any output. wchan in the dump names the syscall it went into
	// and did not come back from.
	bool play_dumped = false;

	for (;;) {
		sleep(1);

		// Above every other real-time thread, so this still runs while one of
		// them holds the core.
		logging_follow_kernel();
		logging_sync();

		unsigned turns = audio_loop_turns();
		unsigned turns_this_second = turns - last_turns;
		last_turns = turns;

		long waiting_ms = audio_play_request_age_ms();
		if (waiting_ms >= WATCHDOG_PLAY_STALL_MS) {
			if (!play_dumped) {
				play_dumped = true;
				fprintf(stderr, "watchdog: the playback thread has not taken a play request for %ld ms -- thread dump:\n",
						waiting_ms);
				watchdog_dump_threads();
				logging_sync();
			}
		} else {
			play_dumped = false;
		}

		uint32_t now = ui_heartbeat;
		if (now != last) {
			if (dumped) {
				fprintf(stderr, "watchdog: UI recovered after ~%d s\n", stalled_for);
			}
			last = now;
			stalled_for = 0;
			dumped = false;
			continue;
		}

		stalled_for++;
		if (stalled_for >= WATCHDOG_STALL_SECONDS && !dumped) {
			fprintf(stderr, "watchdog: UI thread has not run for %d s (playback loop %u turns in the last second) "
							"-- thread dump:\n",
					stalled_for, turns_this_second);
			watchdog_dump_threads();
			logging_sync();
			dumped = true; // once per stall, not once per second
		}
	}

	return NULL;
}

void watchdog_start(void) {
	pthread_t thread;
	if (pthread_create(&thread, NULL, watchdog_thread, NULL) == 0) {
		pthread_detach(thread);
	}
}

// Runs on SIGTERM and the other "stop now" signals.
//
// These are not faults, so the crash handler above never sees them. The
// interesting part is not the signal but the sender: SA_SIGINFO carries the pid
// of whoever asked, so a supervisor script killing the player and the user
// holding the power button can be told apart afterwards.
//
// It reports and then dies the way it would have died anyway: default action,
// re-raise. Nothing about the shutdown changes.
static void terminate_handler(int sig, siginfo_t *info, void *context) {
	(void)context;

	const char *name = "signal";
	switch (sig) {
	case SIGTERM:
		name = "SIGTERM (asked to stop)";
		break;
	case SIGINT:
		name = "SIGINT";
		break;
	case SIGQUIT:
		name = "SIGQUIT";
		break;
	case SIGHUP:
		name = "SIGHUP";
		break;
	default:
		break;
	}

	write_raw("\n*** sonix_player is being stopped: ");
	write_raw(name);
	write_raw(" ***\n");

	// si_pid is 0 when the kernel sent it rather than a process.
	if (info) {
		write_raw("*** sent by pid ");
		write_dec((unsigned long)info->si_pid);
		write_raw(" uid ");
		write_dec((unsigned long)info->si_uid);
		write_raw("\n");
	}

	write_crumbs();

	library_scan_stop();

	fsync(STDERR_FILENO);
	sync();

	signal(sig, SIG_DFL);
	raise(sig);
}

void install_signal_guards(void) {
	// A closed socket or pipe must never be fatal: a daemon that drops a
	// socket mid-write (wpa_supplicant, bluealsa) would otherwise be a
	// boot loop.
	signal(SIGPIPE, SIG_IGN);

	// A stack overflow raises SIGSEGV with no room left to run the handler in,
	// and the handler then faults again and the process dies with nothing in
	// the log. SA_ONSTACK sends it to the separate stack instead; the kernel
	// ignores the flag on a thread that has none.
	thread_signal_stack();

	// sigaction, not signal(): SA_SIGINFO is what carries the faulting
	// address and the register state the log needs.
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = crash_handler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&sa.sa_mask);

	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);

	// The other way a process ends: someone asks it to. SIGKILL is missing
	// from this list because it cannot be caught -- what catches that one is
	// the kernel's own log, read back at the next start (see
	// logging_report_previous_run).
	struct sigaction term;
	memset(&term, 0, sizeof(term));
	term.sa_sigaction = terminate_handler;
	term.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&term.sa_mask);

	sigaction(SIGTERM, &term, NULL);
	sigaction(SIGINT, &term, NULL);
	sigaction(SIGQUIT, &term, NULL);
	sigaction(SIGHUP, &term, NULL);
}
