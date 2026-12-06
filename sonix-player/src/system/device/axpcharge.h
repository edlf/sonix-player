#ifndef AXPCHARGE_H
#define AXPCHARGE_H

#include <stdbool.h>
#include <stdint.h>

// The 4.20 V charge cap, on either player. The player only keeps the flag in
// the ota marker (otamarker.h); /module_driver/charger_setup.sh sets the
// chargers from it, at boot and again whenever the player changes it. The
// charge ends at the lower ceiling, around 80 %.
// The R1's AXP2101 driver also keeps its charger off while the battery is at
// or above the target, and says so in axp_battery/charge_held.

// Sets the cap flag in the ota marker (otamarker.h); charger_setup.sh then
// sets every charger's target: 4.20 V with `cap`, the battery's maximum
// without.
void chargecap_set(bool cap);

// True while the R1's charger is held off at the target.
bool chargecap_held(void);

// True while the charger reports the charge done or held at its target: the
// R1's AXP2101 (axp_battery: charge_held, or the status "Full"), the R3 Pro
// II's MP2731 (mp2731-charger's status "Full"). With the cap on, that is where
// a capped charge ends (chargescale.h).
bool chargecap_reached(void);

// Charging on a player whose AXP2101 PMIC is also its charger: the R1, which
// has no MP2731. The percentage limit in power.c needs the MP2731's node, so on
// this player the current limit is a switch instead: the slow charging flag in
// the ota partition, which charger_setup.sh applies through the AXP2101 driver
// (usb/constant_charge_current_max), 500 mA on and 700 mA off. Nothing here
// writes the PMIC's charging registers directly.

// True on a player charged by the PMIC alone: by the model table when
// system-info.json names one, otherwise by the MP2731's node being absent.
// Decides which controls the Power page shows.
bool axpcharge_applies(void);

// Sets the slow charging flag from `limit_current`; `limit_voltage` (the cap,
// which chargecap_set() sets) only says what axpcharge_holding() reports. Does nothing where
// axpcharge_applies() is false.
void axpcharge_set(bool limit_voltage, bool limit_current);

// Looks again at whether the charge is held, at most every few seconds.
// Called from the power tick.
void axpcharge_tick(void);

// True while the cap is on and the PMIC reports the charge as done, or the
// kernel holds the charger off at its target:
// the cable is in and nothing more goes into the battery. As of the last tick.
bool axpcharge_holding(void);

// One register of the PMIC, read or written over the same bus. Both players
// have the AXP2101, whichever of them charges. False when it does not answer,
// and always on the host.
bool axpcharge_reg_read(uint8_t reg, uint8_t *value);
bool axpcharge_reg_write(uint8_t reg, uint8_t value);

#endif /* AXPCHARGE_H */
