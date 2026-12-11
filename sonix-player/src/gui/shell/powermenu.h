#ifndef POWERMENU_H
#define POWERMENU_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

// What a long press on the power key brings up: shut down, restart, or back
// out. A short press still just toggles the screen.
void powermenu_init(gui_config_t *cfg);

void powermenu_show(void);
bool powermenu_is_open(void);

// Safe to call from the input thread: the panel is raised on the UI thread via
// lv_async_call rather than from underneath it.
void powermenu_request_show(void);

// What the menu's Restart does before handing over to init: settings and
// device state flushed, the stores closed, the screen off, a card repair waited
// for, the library stopped, the databases closed and the card unmounted, then
// sync(). It does not reboot: main() runs it too when the player is stopped
// with SIGINT (adbd's reboot, see the firmware's adb_reboot_prepare.sh).
void powermenu_release_for_reboot(void);

#endif /* POWERMENU_H */
