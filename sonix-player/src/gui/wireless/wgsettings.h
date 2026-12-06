#ifndef WIRELESS_WGSETTINGS_H
#define WIRELESS_WGSETTINGS_H

#include "lvgl/lvgl.h"

#include "src/gui/shell/gui.h"

extern lv_obj_t *wgsettings_screen;

void wgsettings_init(gui_config_t *cfg);
void wgsettings_update(void);

#endif
