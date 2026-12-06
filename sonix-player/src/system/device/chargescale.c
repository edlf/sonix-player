#include "chargescale.h"

#include "src/system/core/config.h"
#include "src/system/device/axpcharge.h"
#include "src/system/device/system.h"
#include "src/system/device/usb.h"

#include <stdio.h>
#include <stdlib.h>

// A learned end of charge outside this is not believed: a reading taken
// before the gauge settled, or a cap that did not apply.
#define FULL_MIN 60
#define FULL_MAX 99

// Read from any thread (the app's status), written on the UI thread only.
static volatile bool want_cap, want_scale;
static volatile int full = CHARGESCALE_DEFAULT_FULL;

// The highest reading of the capped charge now held, -1 when none is.
static int session_max = -1;

void chargescale_set(bool cap, bool scale) {
	want_cap = cap;
	want_scale = scale;
	long learned = config_get_int("power", "capped_full_percent", CHARGESCALE_DEFAULT_FULL);
	full = learned >= FULL_MIN && learned <= FULL_MAX ? (int)learned : CHARGESCALE_DEFAULT_FULL;
}

int chargescale_display(int percent) {
	int f = full;
	if (!want_cap || !want_scale || percent < 0 || f <= 0) {
		return percent;
	}
	int scaled = (percent * 100 + f / 2) / f;
	return scaled > 100 ? 100 : scaled;
}

void chargescale_display_text(char *text, unsigned size) {
	if (!text || text[0] < '0' || text[0] > '9') {
		return;
	}
	snprintf(text, size, "%d", chargescale_display(atoi(text)));
}

void chargescale_tick(void) {
	if (!want_cap || !usb_vbus_present() || !chargecap_reached()) {
		session_max = -1;
		return;
	}
	const char *text = read_battery_percent();
	if (!text || text[0] < '0' || text[0] > '9') {
		return;
	}
	int percent = atoi(text);
	if (percent < FULL_MIN || percent > FULL_MAX || percent <= session_max) {
		return;
	}
	session_max = percent;
	if (percent != full) {
		printf("chargescale: the capped charge ends at %d%% (was %d%%)\n", percent, full);
		full = percent;
		config_set_int("power", "capped_full_percent", percent);
		config_save();
	}
}
