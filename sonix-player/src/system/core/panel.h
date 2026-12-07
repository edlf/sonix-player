#ifndef PANEL_H
#define PANEL_H

#include <stdbool.h>

// The touchscreen's evdev node.
//
// Declared here, defined in display.c -- that is where touch is opened -- with an
// empty version for the host build. system.c watches the same node for the
// double-tap wake, which the controller reports as a power-key press.

// The evdev node LVGL's indev opened: the one that reports itself as a touch
// panel, or event1 and then event0 when none does. NULL when there is no touch
// device.
const char *panel_touch_device(void);

#endif /* PANEL_H */
