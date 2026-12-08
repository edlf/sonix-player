#include "fwupdate.h"

#include <stdio.h>

#include "lvgl/lvgl.h"

#include "src/gui/shell/confirm.h"
#include "src/gui/shell/gui.h"
#include "src/system/device/firmware.h"

// After the question has closed, then the file is looked for: on success the
// screen fades out, and a card left over it would be the last thing drawn.
static void sd_run(void *unused) {
	(void)unused;
	char path[512];
	if (!firmware_update_file_find(path, sizeof(path))) {
		gui_notify_popup("system_update_file_missing");
		return;
	}
	printf("firmware: update file %s\n", path);
	firmware_update_start();
}

static void update_cb(void *user) {
	(void)user;
	lv_async_call(sd_run, NULL);
}

void fwupdate_show(void) {
	confirm_show("system_update_firmware", "system_update_confirm", "system_update", update_cb, NULL);
}
