#include "axpcharge.h"

#include "src/system/device/otamarker.h"
#include "src/system/device/sysinfo.h"
#include "src/system/device/system.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MP2731_NODE "/sys/class/power_supply/mp2731-charger"

bool axpcharge_applies(void) {
	static int answer = -1;
	if (answer < 0) {
		const sysinfo_model_t *model = sysinfo_model();
		answer = model ? model->pmic_charger : access(MP2731_NODE, F_OK) != 0;
	}
	return answer != 0;
}

#ifdef HOST_BUILD

// The simulator has no PMIC: the switches are shown and saved, nothing more.
void chargecap_set(bool cap) { (void)cap; }
bool chargecap_held(void) { return false; }
bool chargecap_reached(void) { return false; }
void axpcharge_set(bool limit_voltage, bool limit_current) {
	(void)limit_voltage;
	(void)limit_current;
}
void axpcharge_tick(void) {}
bool axpcharge_holding(void) { return false; }

#else

#define PSY_DIR "/sys/class/power_supply/"

static long read_long(const char *supply, const char *file) {
	char path[128];
	snprintf(path, sizeof(path), PSY_DIR "%s/%s", supply, file);
	long v = -1;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fscanf(f, "%ld", &v) != 1) {
			v = -1;
		}
		fclose(f);
	}
	return v;
}

// Only the flag: charger_setup.sh, which the ota marker's worker runs once the
// flag is on the flash, sets the chargers from it.
void chargecap_set(bool cap) { otamarker_set_charge_cap(cap); }

bool chargecap_held(void) { return read_long("axp_battery", "charge_held") == 1; }

// A power supply's status reads "Full".
static bool supply_full(const char *supply) {
	char path[128], s[16] = "";
	snprintf(path, sizeof(path), PSY_DIR "%s/status", supply);
	FILE *f = fopen(path, "r");
	if (f) {
		if (!fgets(s, sizeof(s), f)) {
			s[0] = '\0';
		}
		fclose(f);
	}
	return strncmp(s, "Full", 4) == 0;
}

bool chargecap_reached(void) {
	if (axpcharge_applies()) {
		return chargecap_held() || supply_full("axp_battery");
	}
	return supply_full("mp2731-charger");
}

// How often the tick looks at whether the charge is held.
#define HOLD_CHECK_MS 5000

static bool configured;
static bool want_voltage;
static bool holding;
static long long next_ms;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void update_holding(void) { holding = chargecap_held() || (want_voltage && supply_full("axp_battery")); }

// Only the flag, as for the cap: charger_setup.sh sets the charge current
// (usb/constant_charge_current_max) from it.
void axpcharge_set(bool limit_voltage, bool limit_current) {
	if (!axpcharge_applies()) {
		return;
	}
	configured = true;
	want_voltage = limit_voltage;
	otamarker_set_slow_charge(limit_current);
	update_holding();
	next_ms = now_ms() + HOLD_CHECK_MS;
	printf("axpcharge: 4.20 V cap %s, 500 mA limit %s\n", limit_voltage ? "on" : "off", limit_current ? "on" : "off");
}

void axpcharge_tick(void) {
	if (!configured || now_ms() < next_ms) {
		return;
	}
	next_ms = now_ms() + HOLD_CHECK_MS;
	update_holding();
}

bool axpcharge_holding(void) { return holding; }


#endif /* HOST_BUILD */
