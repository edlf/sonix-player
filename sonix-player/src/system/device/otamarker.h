#ifndef OTAMARKER_H
#define OTAMARKER_H

#include <stdbool.h>

// The settings read at boot before any filesystem holding a configuration is
// mounted: kept in raw NAND, in a block of /dev/mtd5 (the ota partition) that
// holds nothing else, as 19 bytes at 0x20000:
//
//     theme:T,aA,cC,lL,sS
//
//   T  1 light, 2 dark
//   A  the accent, 0-6, the index into theme.c's ACCENT_COLORS
//   C  1 when BOOTLOGO_CUSTOM_FILE is the logo to show
//   L  1 when the battery is charged to 4.20 V at most (the Power page's
//      charge limit)
//   S  1 when the R1 charges at 500 mA (the Power page's 500 mA switch), 0
//      at 700 mA
//
// Who reads them:
//
//   * `/etc/init.d/S11jpeg_display_shell` the first 13 bytes, for the boot
//     logo (bootlogo.h). The first seven are the stock firmware's own marker,
//     which its script reads as "theme:1" or "theme:2".
//   * `/module_driver/charger_setup.sh` the ",lL,sS" after them, to set the
//     chargers at boot, before the player runs. A flag missing is as 0.
//
// The player never sets the chargers itself: once a write that changes L or S
// is on the flash, it runs charger_setup.sh again, which reads them back.
//
// The marker is written with the stock tools, `flash_erase` on the block and
// `nandwrite` of one page, on a thread of its own, and only when it differs
// from what is on the flash: NAND has a finite number of erase cycles. Nothing
// is written until both the theme and the charge limit are known, so no field
// is ever written from a guess. Every call returns at once, and all are no-ops
// on a device without a writable /dev/mtd5 and on the host build.

// The boot logo's fields: T, A and C.
void otamarker_set_theme(bool dark, int accent, bool custom_logo);

// C alone, after the custom logo is made or removed.
void otamarker_set_custom_logo(bool custom_logo);

// The charge limit flag, L.
void otamarker_set_charge_cap(bool cap);

// The slow charging flag, S; 0 until this is called (the R3 Pro II never
// does).
void otamarker_set_slow_charge(bool slow);

#endif /* OTAMARKER_H */
