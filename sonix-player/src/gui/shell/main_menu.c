#include "main_menu.h"

#include <stdint.h>

#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/morepage.h"
#include "src/gui/library/music.h"
#include "src/gui/settings/musicsettings.h"
#include "src/gui/settings/settings.h"
#include "src/gui/wireless/wireless.h"
#include "src/gui/shell/switcher.h"

#include "lvgl/lvgl.h"

lv_obj_t *main_menu_screen;

void main_menu_init(gui_config_t *cfg) {
	// Music opens with the card out or at a computer, and says so on its own
	// page.
	const grid_entry_t entries[] = {
		{"music", &icon_menu_music, &music_screen},
		{"wireless", &icon_menu_wireless, &wireless_screen},
		// The door to the More page, which holds the DAC and anything else
		// that does not fit.
		{"more", &icon_menu_more, &morepage_screen},
		{"settings", &icon_menu_settings, &settings_screen},
		// The sound settings; the library and playback ones stay behind the
		// Music section's gear.
		{"audio_settings", &icon_menu_audio_settings, &audiosettings_screen},
	};

	gridpage_build(main_menu_screen, cfg, entries, (int)(sizeof(entries) / sizeof(entries[0])), 2, 3, false);
}
