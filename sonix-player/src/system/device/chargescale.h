#ifndef CHARGESCALE_H
#define CHARGESCALE_H

#include <stdbool.h>

// The battery level as shown, scaled under the 4.20 V charge cap.
//
// With the cap on, the charge ends where the fuel gauge's profile -- made for
// the battery's full 4.40 V -- reads about 87 %. With the Power page's
// "Show the limited charge as 100%" on as well, the level shown is scaled so
// that point reads 100 %. Only what is shown: the status bar, the app and the
// charging screen. Everything that decides something from the level (the
// percentage charge limit, the low-battery shutdown, the update's battery
// check) keeps the gauge's own reading, and so do the kernel and the recovery.
//
// Where the capped charge ends is learned: while the cable is in and the
// charger has stopped at the cap (chargecap_reached()), the highest reading of
// that charge is kept as full, in the settings. Until a capped charge has
// ended once, CHARGESCALE_DEFAULT_FULL.

#define CHARGESCALE_DEFAULT_FULL 87

// The two switches, from the settings. On the UI thread (or the main thread
// before it runs): it reads the learned level from the configuration.
void chargescale_set(bool cap, bool scale);

// `percent` (the gauge's reading, 0-100) as it is to be shown; unchanged
// unless both switches are on. Any thread.
int chargescale_display(int percent);

// The same for a level as text ("87", or "!!" for none), in place.
void chargescale_display_text(char *text, unsigned size);

// Learns where a capped charge ends. From the power tick, on the UI thread.
void chargescale_tick(void);

#endif /* CHARGESCALE_H */
