#ifndef DISPLAY_H
#define DISPLAY_H

#include "lvgl/lvgl.h"

// The display and the touch panel, set up for LVGL: on the device the
// framebuffer (page-flipped) and the evdev touch panel, on the host
// an SDL window, the mouse, and the keyboard as the case buttons. Pointer
// tuning (kinetic scroll, taps that were drags) is the same on both. The
// rest of the display interface -- wake and capture -- is declared in
// src/system/device/power.h and src/system/core/panel.h.

// NULL when there is no display to draw on.
lv_display_t *display_init(void);
// Runs `hook` on every touch press, on the GUI thread, before the object under
// the finger gets the press: the interface uses it to finish building its pages
// before the first tap reaches one (gui.c, deferred pages).
void display_set_press_hook(void (*hook)(void));

// The panel size the interface is laid out at, in this order: SONIX_PANEL
// ("480x800"); the model named in system-info.json; the model whose panel
// exactly matches the framebuffer (fb_w/fb_h, 0 where there is none);
// SCREEN_WIDTH x SCREEN_HEIGHT.
void panel_size(int *width, int *height, int fb_w, int fb_h);

#endif /* DISPLAY_H */
