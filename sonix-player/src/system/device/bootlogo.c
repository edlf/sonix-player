#include "bootlogo.h"
#include "otamarker.h"

#include "src/system/core/utils.h"
#include "src/system/image/art_shrink.h"
#include "src/system/image/jpeg_planes.h"
#include "src/system/image/jpeg_scaled.h"
#include "src/system/image/png_scaled.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ACCENT_COUNT 7

#define CUSTOM_TMP_FILE BOOTLOGO_CUSTOM_FILE ".tmp"

// What S11jpeg_display_shell shows, and with what: the theme's logo is drawn
// from the masks in LOGO_DIR.
#define LOGO_DIR "/etc/boot-logo"
#define JPEG_DISPLAY_BIN "/usr/bin/sonix_logo"

// Pictures larger than this are refused rather than read into memory.
#define SOURCE_MAX_BYTES (32L * 1024 * 1024)

// The most a progressive JPEG's plane decode may take, as for cover art.
#define PLANES_BUDGET_BYTES (12u * 1024u * 1024u)

// Above 90 the encoder keeps the colour at full resolution: logos are mostly
// sharp coloured edges.
#define CUSTOM_JPEG_QUALITY 92

bool bootlogo_has_custom(void) { return access(BOOTLOGO_CUSTOM_FILE, R_OK) == 0; }

void bootlogo_follow(bool dark, int accent) {
	if (accent < 0 || accent >= ACCENT_COUNT) {
		accent = 0;
	}
	otamarker_set_theme(dark, accent, bootlogo_has_custom());
}

// The theme logo's colours, RRGGBB as sonix_logo takes them: the accents in
// ACCENT_COLORS' order (theme.c), and the background and text of each theme.
// S11jpeg_display_shell has the same table.
static const char *const ACCENT_HEX[ACCENT_COUNT] = {"3584e4", "ff7800", "e5a50a", "2ec27e",
													 "9141ac", "d56199", "a51d2d"};
#define DARK_COLOURS "000000 efeff7"
#define LIGHT_COLOURS "eeeef6 636363"

static bool show_file(const char *path) {
	if (access(path, R_OK) != 0) {
		return false;
	}
	char cmd[300];
	snprintf(cmd, sizeof(cmd), JPEG_DISPLAY_BIN " '%s' >/dev/null 2>&1", path);
	return system(cmd) == 0;
}

static bool show_theme_logo(bool dark, int accent) {
	char cmd[160];
	snprintf(cmd, sizeof(cmd), JPEG_DISPLAY_BIN " -m " LOGO_DIR " %s %s >/dev/null 2>&1",
			 dark ? DARK_COLOURS : LIGHT_COLOURS, ACCENT_HEX[accent]);
	return system(cmd) == 0;
}

bool bootlogo_show_now(bool dark, int accent) {
	if (accent < 0 || accent >= ACCENT_COUNT) {
		accent = 0;
	}
	if (bootlogo_has_custom() && show_file(BOOTLOGO_CUSTOM_FILE)) {
		return true;
	}
	return show_theme_logo(dark, accent);
}

void bootlogo_clear_custom(void) {
	if (remove(BOOTLOGO_CUSTOM_FILE) == 0) {
		otamarker_set_custom_logo(false);
	}
}

// The whole file in memory, or NULL.
static uint8_t *read_source(const char *path, size_t *size_out) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	uint8_t *data = NULL;
	if (fseek(f, 0, SEEK_END) == 0) {
		long size = ftell(f);
		if (size > 16 && size <= SOURCE_MAX_BYTES && fseek(f, 0, SEEK_SET) == 0) {
			data = malloc((size_t)size);
			if (data && fread(data, 1, (size_t)size, f) == (size_t)size) {
				*size_out = (size_t)size;
			} else {
				free(data);
				data = NULL;
			}
		}
	}
	fclose(f);
	return data;
}

// RGB888 at a size no smaller than the decoders can manage for `box`, the
// longest edge of the logo.
static uint8_t *decode_source(const uint8_t *data, size_t size, int box, int *w, int *h) {
	if (data[0] == 0xFF && data[1] == 0xD8) {
		uint8_t *rgb = jpeg_scaled_decode(data, size, box / 2, w, h, NULL, NULL);
		if (!rgb) {
			rgb = jpeg_planes_decode(data, size, box * 2, PLANES_BUDGET_BYTES, w, h, NULL);
		}
		return rgb;
	}
	if (data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
		return png_scaled_decode(data, size, box, w, h);
	}
	return NULL;
}

// `src` scaled to cover dw x dh and cropped to it around the centre. One scale
// for both axes: each output pixel averages the source pixels it covers when
// shrinking, and is interpolated between the nearest four when enlarging.
static uint8_t *cover_resample(const uint8_t *src, int sw, int sh, int dw, int dh) {
	uint8_t *dst = malloc((size_t)dw * (size_t)dh * 3);
	if (!dst) {
		return NULL;
	}

	double scale = (double)dw / sw > (double)dh / sh ? (double)dw / sw : (double)dh / sh;
	double step = 1.0 / scale; // source pixels per output pixel
	double left = (sw - dw * step) / 2.0;
	double top = (sh - dh * step) / 2.0;

	for (int y = 0; y < dh; y++) {
		uint8_t *out = dst + (size_t)y * dw * 3;
		for (int x = 0; x < dw; x++, out += 3) {
			if (step >= 1.0) {
				int x0 = (int)(left + x * step);
				int x1 = (int)(left + (x + 1) * step);
				int y0 = (int)(top + y * step);
				int y1 = (int)(top + (y + 1) * step);
				x1 = x1 > x0 ? x1 : x0 + 1;
				y1 = y1 > y0 ? y1 : y0 + 1;
				x1 = x1 < sw ? x1 : sw;
				y1 = y1 < sh ? y1 : sh;
				uint32_t sum[3] = {0, 0, 0};
				uint32_t n = 0;
				for (int sy = y0; sy < y1; sy++) {
					const uint8_t *p = src + ((size_t)sy * sw + x0) * 3;
					for (int sx = x0; sx < x1; sx++, p += 3) {
						sum[0] += p[0];
						sum[1] += p[1];
						sum[2] += p[2];
						n++;
					}
				}
				n = n ? n : 1;
				out[0] = (uint8_t)(sum[0] / n);
				out[1] = (uint8_t)(sum[1] / n);
				out[2] = (uint8_t)(sum[2] / n);
			} else {
				double fx = left + (x + 0.5) * step - 0.5;
				double fy = top + (y + 0.5) * step - 0.5;
				fx = fx < 0 ? 0 : (fx > sw - 1 ? sw - 1 : fx);
				fy = fy < 0 ? 0 : (fy > sh - 1 ? sh - 1 : fy);
				int ix = (int)fx;
				int iy = (int)fy;
				int nx = ix + 1 < sw ? ix + 1 : ix;
				int ny = iy + 1 < sh ? iy + 1 : iy;
				double ax = fx - ix;
				double ay = fy - iy;
				const uint8_t *p00 = src + ((size_t)iy * sw + ix) * 3;
				const uint8_t *p10 = src + ((size_t)iy * sw + nx) * 3;
				const uint8_t *p01 = src + ((size_t)ny * sw + ix) * 3;
				const uint8_t *p11 = src + ((size_t)ny * sw + nx) * 3;
				for (int c = 0; c < 3; c++) {
					double top_row = p00[c] + (p10[c] - p00[c]) * ax;
					double bottom_row = p01[c] + (p11[c] - p01[c]) * ax;
					out[c] = (uint8_t)(top_row + (bottom_row - top_row) * ay + 0.5);
				}
			}
		}
	}
	return dst;
}

// `len` bytes to BOOTLOGO_CUSTOM_FILE through a temporary file, so a write
// cut short never leaves half a picture under the real name.
static bool save_custom(const uint8_t *jpeg, size_t len) {
	FILE *f = fopen(CUSTOM_TMP_FILE, "wb");
	if (!f) {
		return false;
	}
	bool ok = fwrite(jpeg, 1, len, f) == len;
	ok = fflush(f) == 0 && ok;
	ok = fsync(fileno(f)) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(CUSTOM_TMP_FILE, BOOTLOGO_CUSTOM_FILE) != 0) {
		remove(CUSTOM_TMP_FILE);
		return false;
	}
	return true;
}

bool bootlogo_make_custom(const char *image_path, int width, int height) {
	if (!image_path || width <= 0 || height <= 0) {
		return false;
	}

	size_t size = 0;
	uint8_t *data = read_source(image_path, &size);
	if (!data) {
		fprintf(stderr, "bootlogo: cannot read %s\n", image_path);
		return false;
	}

	int sw = 0, sh = 0;
	uint8_t *rgb = decode_source(data, size, width > height ? width : height, &sw, &sh);
	free(data);
	if (!rgb || sw <= 0 || sh <= 0) {
		free(rgb);
		fprintf(stderr, "bootlogo: %s is not a picture that can be decoded\n", image_path);
		return false;
	}

	uint8_t *logo = cover_resample(rgb, sw, sh, width, height);
	free(rgb);
	if (!logo) {
		return false;
	}

	size_t len = 0;
	uint8_t *jpeg = art_encode_jpeg(logo, width, height, CUSTOM_JPEG_QUALITY, &len);
	free(logo);
	if (!jpeg) {
		return false;
	}

	bool ok = save_custom(jpeg, len);
	free(jpeg);
	if (!ok) {
		fprintf(stderr, "bootlogo: cannot write %s\n", BOOTLOGO_CUSTOM_FILE);
		return false;
	}

	printf("bootlogo: %s (%dx%d) saved as the boot logo, %zu bytes\n", image_path, sw, sh, len);
	otamarker_set_custom_logo(true);
	return true;
}
