#ifndef BOOTLOGO_H
#define BOOTLOGO_H

#include <stdbool.h>

// The picture shown while the player boots: which one, and the user's own.
//
// It is drawn by `/etc/init.d/S11jpeg_display_shell`, long before the player
// runs and before any filesystem holding a configuration is mounted, from the
// theme, accent and custom logo fields of the ota marker (otamarker.h). It
// shows the custom file, or draws the theme's logo from the masks in
// /etc/boot-logo in the theme's and the accent's colours;
// with a custom logo it also mounts userdata early so the file is there in
// time.

// The user's own logo, on the userdata partition.
#define BOOTLOGO_CUSTOM_FILE "/usr/data/bootlogo.jpeg"

// Brings the ota marker in line with the theme, the accent and whether a
// custom logo exists (otamarker.h). Returns at once.
void bootlogo_follow(bool dark, int accent);

// Whether a custom logo is set.
bool bootlogo_has_custom(void);

// Makes `image_path` (a JPEG or a PNG) the boot logo: scaled to cover
// `width` x `height`, cropped to it around the centre, and saved as a baseline
// JPEG at BOOTLOGO_CUSTOM_FILE. Blocks for the decode and the encode, so it is
// called off the UI thread. False when the picture cannot be read or the file
// cannot be written; the previous logo is then left as it was.
bool bootlogo_make_custom(const char *image_path, int width, int height);

// Back to the theme's logo: deletes the custom file.
void bootlogo_clear_custom(void);

// Draws the boot logo now, the one S11jpeg_display_shell would pick for this
// theme and accent: the custom file when there is one, otherwise the theme's
// own. Blocks while sonix_logo runs. False
// when nothing could be shown.
bool bootlogo_show_now(bool dark, int accent);

#endif /* BOOTLOGO_H */
