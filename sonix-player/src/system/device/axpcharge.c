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
bool axpcharge_reg_read(uint8_t reg, uint8_t *value) {
	(void)reg;
	(void)value;
	return false;
}
bool axpcharge_reg_write(uint8_t reg, uint8_t value) {
	(void)reg;
	(void)value;
	return false;
}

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

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>

#define AXP_BUS "/dev/i2c-0"
#define AXP_ADDR 0x34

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

// One SMBus byte transfer. I2C_SLAVE_FORCE because the PMIC's own driver holds
// the address.
static bool xfer(uint8_t reg, uint8_t *value, bool write) {
	int fd = open(AXP_BUS, O_RDWR);
	if (fd < 0) {
		return false;
	}
	bool ok = false;
	if (ioctl(fd, I2C_SLAVE_FORCE, AXP_ADDR) >= 0) {
		union i2c_smbus_data data;
		data.byte = write ? *value : 0;
		struct i2c_smbus_ioctl_data args = {
			.read_write = write ? I2C_SMBUS_WRITE : I2C_SMBUS_READ,
			.command = reg,
			.size = I2C_SMBUS_BYTE_DATA,
			.data = &data,
		};
		if (ioctl(fd, I2C_SMBUS, &args) >= 0) {
			if (!write) {
				*value = data.byte;
			}
			ok = true;
		}
	}
	close(fd);
	return ok;
}

static bool axp_read(uint8_t reg, uint8_t *value) { return xfer(reg, value, false); }
static bool axp_write(uint8_t reg, uint8_t value) { return xfer(reg, &value, true); }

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

bool axpcharge_reg_read(uint8_t reg, uint8_t *value) { return axp_read(reg, value); }
bool axpcharge_reg_write(uint8_t reg, uint8_t value) { return axp_write(reg, value); }

#endif /* HOST_BUILD */
