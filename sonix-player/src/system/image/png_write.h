#ifndef PNG_WRITE_H
#define PNG_WRITE_H

#include <stdbool.h>
#include <stdint.h>

// Writes a truecolour PNG from an RGB565 frame, that is from a framebuffer page
// as it stands.
//
// It serves screenshots and nothing else, and is written accordingly: one input
// format, no transparency, no interlacing, filter zero on every row. The
// resulting PNG opens anywhere.
//
// Compressed with zlib (linked in).
bool png_write_rgb565(const char *path, const uint16_t *pixels, int width, int height);

#endif /* PNG_WRITE_H */
