#ifndef MUSICSETTINGS_H
#define MUSICSETTINGS_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// Settings that belong to the music library rather than to the device: reached
// from the icon in the corner of the Music page, opposite the back button.
extern lv_obj_t *musicsettings_screen;

// The sound: bit-perfect, ReplayGain, the equalisers and effects, the volume
// limit and the DAC. Reached from the main menu's Audio settings tile and from
// the player's menu.
extern lv_obj_t *audiosettings_screen;

void musicsettings_init(gui_config_t *cfg);
// The audio settings these pages hold, applied at start-up before the pages
// are built.
void musicsettings_apply_at_boot(void);

// The EQ page, so the control centre's quick button can open it on a long
// press. It is a settings page like any other -- switch_screen() takes it.
lv_obj_t *musicsettings_eq_screen(void);

// Switches it on or off from outside (the control centre's quick
// buttons), keeping the page's own switches and sliders in step.
void musicsettings_set_eq_enabled(bool enabled);

// The same for the other two the control centre exposes: the crossfade, which
// has a page of its own, and the 6 dB gain step, a plain switch on this page.
// Both are shortcuts, not second copies -- they read and write the one
// setting, and the page follows.
lv_obj_t *musicsettings_fade_screen(void);

// The playback options page, which holds the music sleep timer: what the
// control centre's sleep button for music opens on a long press.
lv_obj_t *musicsettings_playback_screen(void);
bool musicsettings_fade_enabled(void);
void musicsettings_set_fade_enabled(bool enabled);

// Which of the two shuffles "Play in random order" starts: with this on it is
// the one that comes round again instead of stopping at the end of the deal.
// Only that action reads it; the player's mode button still reaches both.
bool musicsettings_endless_shuffle(void);

bool musicsettings_high_gain(void);
void musicsettings_set_high_gain(bool enabled);

// Gapless playback, which the control centre also switches. The getter answers
// with what the audio engine is doing, the one state both places draw.
bool musicsettings_gapless_enabled(void);
void musicsettings_set_gapless_enabled(bool enabled);

#endif /* MUSICSETTINGS_H */
