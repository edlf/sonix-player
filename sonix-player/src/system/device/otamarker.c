#include "otamarker.h"

#include "src/system/core/utils.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// See otamarker.h for the marker and who reads it.
#define MTD_DEVICE "/dev/mtd5"
#define MARKER_OFFSET "0x20000"
#define MARKER_LENGTH 19 // "theme:T,aA,cC,lL,sS"

#define MARKER_READ_FILE "/tmp/.ota_marker"
#define MARKER_WRITE_FILE "/tmp/.ota_marker_new"

// Sets the chargers from the flags in the marker, as at boot.
#define CHARGER_SETUP "/module_driver/charger_setup.sh"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool worker_running;
static bool have_theme; // false until the theme has said what it is
static bool want_dark;
static int want_accent;
static bool want_custom;
static int want_cap = -1; // the charge limit flag, -1 until known
static int want_slow;		 // the slow charging flag, 0 until set
static unsigned generation; // bumped by every request, so the worker sees a new one

// The marker on the flash now, NUL-terminated in `out` (MARKER_LENGTH + 1
// bytes). An erased page reads back as 0xFF bytes, which never match a marker.
static bool read_marker(char *out) {
	memset(out, 0, MARKER_LENGTH + 1);

	// nanddump wants somewhere to put its bytes and will not simply hand them
	// back.
	char cmd[256];
	snprintf(cmd, sizeof(cmd), "nanddump -q -s %s -l %d %s -a > %s 2>/dev/null", MARKER_OFFSET, MARKER_LENGTH,
			 MTD_DEVICE, MARKER_READ_FILE);
	if (system(cmd) != 0) {
		return false;
	}

	FILE *f = fopen(MARKER_READ_FILE, "rb");
	if (!f) {
		return false;
	}
	size_t got = fread(out, 1, MARKER_LENGTH, f);
	fclose(f);
	remove(MARKER_READ_FILE);
	out[got] = '\0';
	return true;
}

// Erases the block and writes `marker` into its first page; nandwrite -p pads
// the page with 0xFF.
static bool write_marker(const char *marker) {
	FILE *f = fopen(MARKER_WRITE_FILE, "wb");
	if (!f) {
		return false;
	}
	bool written = fwrite(marker, 1, strlen(marker), f) == strlen(marker);
	if (fclose(f) != 0 || !written) {
		remove(MARKER_WRITE_FILE);
		return false;
	}

	char cmd[256];
	snprintf(cmd, sizeof(cmd), "flash_erase -q %s %s 1", MTD_DEVICE, MARKER_OFFSET);
	if (system(cmd) != 0) {
		fprintf(stderr, "otamarker: flash_erase failed\n");
		remove(MARKER_WRITE_FILE);
		return false;
	}
	snprintf(cmd, sizeof(cmd), "nandwrite -q -s %s -p %s %s", MARKER_OFFSET, MTD_DEVICE, MARKER_WRITE_FILE);
	bool ok = system(cmd) == 0;
	remove(MARKER_WRITE_FILE);
	if (!ok) {
		fprintf(stderr, "otamarker: nandwrite failed\n");
	}
	return ok;
}

// The charging flags, ",lL,sS", of a marker: everything from its ",l".
static const char *charge_flags(const char *marker) {
	const char *flags = strstr(marker, ",l");
	return flags ? flags : "";
}

static void *worker_main(void *arg) {
	(void)arg;
	thread_be_background("ota marker");

	for (;;) {
		pthread_mutex_lock(&lock);
		unsigned seen = generation;
		char wanted[MARKER_LENGTH + 1];
		snprintf(wanted, sizeof(wanted), "theme:%d,a%d,c%d,l%d,s%d", want_dark ? 2 : 1, want_accent,
				 want_custom ? 1 : 0, want_cap, want_slow);
		pthread_mutex_unlock(&lock);

		char current[MARKER_LENGTH + 1];
		bool known = read_marker(current);
		if (!known || strcmp(current, wanted) != 0) {
			if (write_marker(wanted)) {
				printf("otamarker: %s written to %s\n", wanted, MTD_DEVICE);
				// charger_setup.sh reads the flags from the flash: only now
				// are the new ones there for it.
				if (!known || strcmp(charge_flags(current), charge_flags(wanted)) != 0) {
					int status = system("sh " CHARGER_SETUP);
					printf("otamarker: %s %s\n", CHARGER_SETUP, status == 0 ? "applied the charging flags" : "failed");
				}
			}
		}

		pthread_mutex_lock(&lock);
		if (generation == seen) {
			worker_running = false;
			pthread_mutex_unlock(&lock);
			return NULL;
		}
		pthread_mutex_unlock(&lock);
	}
}

// Starts the worker, or leaves the running one to pick the request up.
// Called with the lock held; releases it.
static void kick_locked(void) {
	if (!have_theme || want_cap < 0 || access(MTD_DEVICE, W_OK) != 0) {
		pthread_mutex_unlock(&lock);
		return;
	}
	generation++;
	if (worker_running) {
		pthread_mutex_unlock(&lock);
		return;
	}
	worker_running = true;
	pthread_mutex_unlock(&lock);

	pthread_t thread;
	if (pthread_create(&thread, NULL, worker_main, NULL) != 0) {
		pthread_mutex_lock(&lock);
		worker_running = false;
		pthread_mutex_unlock(&lock);
		return;
	}
	pthread_detach(thread);
}

void otamarker_set_theme(bool dark, int accent, bool custom_logo) {
	pthread_mutex_lock(&lock);
	have_theme = true;
	want_dark = dark;
	want_accent = accent;
	want_custom = custom_logo;
	kick_locked();
}

void otamarker_set_custom_logo(bool custom_logo) {
	pthread_mutex_lock(&lock);
	want_custom = custom_logo;
	kick_locked();
}

void otamarker_set_charge_cap(bool cap) {
	pthread_mutex_lock(&lock);
	if (want_cap == (cap ? 1 : 0)) {
		pthread_mutex_unlock(&lock);
		return;
	}
	want_cap = cap ? 1 : 0;
	kick_locked();
}

void otamarker_set_slow_charge(bool slow) {
	pthread_mutex_lock(&lock);
	if (want_slow == (slow ? 1 : 0)) {
		pthread_mutex_unlock(&lock);
		return;
	}
	want_slow = slow ? 1 : 0;
	kick_locked();
}
