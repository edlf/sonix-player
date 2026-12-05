#ifndef DISPLAY_H
#define DISPLAY_H

#include "lvgl/lvgl.h"

// The display and the touch panel, set up for LVGL: on the device the
// framebuffer (page-flipped, rotatable) and the evdev touch panel, on the host
// an SDL window, the mouse, and the keyboard as the case buttons. Pointer
// tuning (kinetic scroll, taps that were drags) is the same on both. The
// rest of the display interface -- wake, rotation, capture -- is declared in
// src/system/device/power.h and src/system/core/panel.h.

// NULL when there is no display to draw on.
lv_display_t *display_init(void);

// The panel size the interface is laid out at, in this order: SONIX_PANEL
// ("480x800"); the model named in system-info.json; the model whose panel
// exactly matches the framebuffer (fb_w/fb_h, 0 where there is none);
// SCREEN_WIDTH x SCREEN_HEIGHT.
void panel_size(int *width, int *height, int fb_w, int fb_h);

#endif /* DISPLAY_H */
