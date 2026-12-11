// sonix_logo: draws the boot logo on the screen.
//
//     sonix_logo /usr/data/bootlogo.jpeg
//     sonix_logo -m /etc/boot-logo 000000 efeff7 3584e4
//
// The first draws a JPEG. The second draws the theme's logo from two masks,
// <dir>/accent.pgm and <dir>/text.pgm, in three colours given as RRGGBB: the
// background, which fills the screen, then the text and the accent, each laid
// on it as much as its mask covers. A mask is an 8-bit binary PGM, cropped,
// whose place on the screen is a comment in its header, "# at X Y"
// (tools/bootlogo/make_masks.py makes them). Both masks are read before
// anything is drawn, so a missing or broken one leaves the screen as it was.
//
// The open stand-in for Ingenic's cmd_jpeg_display, which did this through
// libhardware2.so and libutils2.so, two closed libraries nothing else uses. It
// does what that program does, in the same order:
//
//   - /dev/fb0 is opened and mapped, and refused below 16 bits per pixel;
//   - the screen is unblanked on a second thread while the picture decodes,
//     since on the R1 unblanking runs the panel's power-up sequence;
//   - the picture is centred on the first page of the framebuffer, cropped
//     evenly on each side when it is larger than the screen, and what it does
//     not cover is left as it was (with masks, the whole page is drawn);
//   - the display is panned to that first page.
//
// It differs in two ways. The exit status says whether the picture was drawn
// (cmd_jpeg_display exited 0 when the file was missing or did not decode, so
// S11jpeg_display_shell could never fall back to the theme's logo), and pixels
// are packed by the framebuffer's own channel layout rather than assuming
// RGB565 or XRGB8888. CMYK JPEGs, which cmd_jpeg_display took, are not read:
// stb_image has no CMYK, and no logo the player writes or ships is one.
//
// Decoding is stb_image's, JPEG only, the copy the player itself uses.
//
// The backlight is not touched: S11jpeg_display_shell turns it on afterwards.

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define STBI_ONLY_JPEG
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "src/system/image/stb_image.h"
#pragma GCC diagnostic pop

#define FB_DEV "/dev/fb0"

static int fb_fd = -1;

static void *unblank(void *unused) {
	(void)unused;
	if (ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK) < 0) {
		fprintf(stderr, "sonix_logo: unblank: %s\n", strerror(errno));
	}
	return NULL;
}

// One 8-bit channel into the bits a framebuffer field describes.
static inline uint32_t channel(uint8_t v, const struct fb_bitfield *f) {
	if (f->length == 0) {
		return 0;
	}
	uint32_t c = f->length >= 8 ? (uint32_t)v << (f->length - 8) : (uint32_t)v >> (8 - f->length);
	return c << f->offset;
}

// Opaque. At 32 bits the top byte is 0xFF even when the driver reports no
// alpha channel, as cmd_jpeg_display and the player's own drawing write it.
static uint32_t opaque(const struct fb_var_screeninfo *var) {
	int bytes = (int)var->bits_per_pixel / 8;
	return var->transp.length ? ((1u << var->transp.length) - 1) << var->transp.offset : bytes == 4 ? 0xFF000000u : 0;
}

static inline uint32_t pack(const struct fb_var_screeninfo *var, uint32_t alpha, uint8_t r, uint8_t g, uint8_t b) {
	return alpha | channel(r, &var->red) | channel(g, &var->green) | channel(b, &var->blue);
}

static inline void put(uint8_t *d, int bytes, uint32_t p) {
	switch (bytes) {
	case 2:
		*(uint16_t *)d = (uint16_t)p;
		break;
	case 3:
		d[0] = (uint8_t)p;
		d[1] = (uint8_t)(p >> 8);
		d[2] = (uint8_t)(p >> 16);
		break;
	default:
		*(uint32_t *)d = p;
		break;
	}
}

static void draw(uint8_t *fb, const struct fb_var_screeninfo *var, int stride, const uint8_t *rgb, int img_w,
				 int img_h) {
	int scr_w = (int)var->xres, scr_h = (int)var->yres;
	int bytes = (int)var->bits_per_pixel / 8;
	// the part of the picture that fits, and where it goes: centred, with any
	// excess cropped equally from both sides
	int w = img_w < scr_w ? img_w : scr_w;
	int h = img_h < scr_h ? img_h : scr_h;
	int src_x = (img_w - w) / 2, src_y = (img_h - h) / 2;
	int dst_x = (scr_w - w) / 2, dst_y = (scr_h - h) / 2;
	uint32_t alpha = opaque(var);

	for (int y = 0; y < h; y++) {
		const uint8_t *s = rgb + ((size_t)(src_y + y) * img_w + src_x) * 3;
		uint8_t *d = fb + (size_t)(dst_y + y) * stride + (size_t)dst_x * bytes;
		for (int x = 0; x < w; x++, s += 3, d += bytes) {
			put(d, bytes, pack(var, alpha, s[0], s[1], s[2]));
		}
	}
}

// -- the theme's logo, from masks

// The most a mask may be on each side; a header asking for more is refused.
#define MASK_MAX_SIDE 4096

typedef struct {
	int x, y, w, h;	  // where on the screen, and the size
	uint8_t *coverage; // w * h bytes, 0 to 255
} mask_t;

typedef struct {
	uint8_t r, g, b;
} rgb_t;

// The next number of a PGM header, skipping white space and comments; a
// comment "# at X Y" sets the mask's place. -1 when there is none.
static long pgm_number(FILE *f, mask_t *m) {
	int c;
	for (;;) {
		c = getc(f);
		if (c == '#') {
			char line[80];
			if (!fgets(line, sizeof(line), f)) {
				return -1;
			}
			int x, y;
			if (sscanf(line, " at %d %d", &x, &y) == 2) {
				m->x = x;
				m->y = y;
			}
		} else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
			break;
		}
	}
	if (c < '0' || c > '9') {
		return -1;
	}
	long n = 0;
	while (c >= '0' && c <= '9') {
		n = n * 10 + (c - '0');
		if (n > 1000000) {
			return -1;
		}
		c = getc(f);
	}
	// one white space character ends the number (and, after the last one,
	// the header)
	return c == EOF ? -1 : n;
}

static bool read_mask(const char *path, mask_t *m) {
	*m = (mask_t){0};
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "sonix_logo: %s: %s\n", path, strerror(errno));
		return false;
	}
	bool ok = false;
	if (getc(f) == 'P' && getc(f) == '5') {
		long w = pgm_number(f, m), h = pgm_number(f, m), max = pgm_number(f, m);
		if (w > 0 && h > 0 && w <= MASK_MAX_SIDE && h <= MASK_MAX_SIDE && max == 255) {
			m->w = (int)w;
			m->h = (int)h;
			m->coverage = malloc((size_t)w * (size_t)h);
			ok = m->coverage && fread(m->coverage, 1, (size_t)w * (size_t)h, f) == (size_t)w * (size_t)h;
		}
	}
	fclose(f);
	if (!ok) {
		fprintf(stderr, "sonix_logo: %s: not an 8-bit binary PGM\n", path);
		free(m->coverage);
		m->coverage = NULL;
	}
	return ok;
}

// RRGGBB, as the shell writes it.
static bool parse_colour(const char *s, rgb_t *out) {
	if (strlen(s) != 6) {
		return false;
	}
	char *end;
	unsigned long v = strtoul(s, &end, 16);
	if (*end) {
		return false;
	}
	*out = (rgb_t){(uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
	return true;
}

static inline uint8_t mix(uint8_t from, uint8_t to, uint8_t a) {
	return (uint8_t)((from * (255 - a) + to * a + 127) / 255);
}

// The mask's colour over the background, by how much it covers each pixel.
// The masks do not overlap, so each is laid on the background alone.
static void draw_mask(uint8_t *fb, const struct fb_var_screeninfo *var, int stride, const mask_t *m, rgb_t bg,
					  rgb_t fg) {
	int bytes = (int)var->bits_per_pixel / 8;
	uint32_t alpha = opaque(var);
	for (int y = 0; y < m->h; y++) {
		int sy = m->y + y;
		if (sy < 0 || sy >= (int)var->yres) {
			continue;
		}
		const uint8_t *c = m->coverage + (size_t)y * m->w;
		for (int x = 0; x < m->w; x++) {
			int sx = m->x + x;
			if (c[x] == 0 || sx < 0 || sx >= (int)var->xres) {
				continue;
			}
			uint8_t a = c[x];
			put(fb + (size_t)sy * stride + (size_t)sx * bytes, bytes,
				pack(var, alpha, mix(bg.r, fg.r, a), mix(bg.g, fg.g, a), mix(bg.b, fg.b, a)));
		}
	}
}

static void draw_masks(uint8_t *fb, const struct fb_var_screeninfo *var, int stride, const mask_t *text,
					   const mask_t *accent, const rgb_t colours[3]) {
	int bytes = (int)var->bits_per_pixel / 8;
	uint32_t p = pack(var, opaque(var), colours[0].r, colours[0].g, colours[0].b);
	for (int y = 0; y < (int)var->yres; y++) {
		uint8_t *d = fb + (size_t)y * stride;
		for (int x = 0; x < (int)var->xres; x++, d += bytes) {
			put(d, bytes, p);
		}
	}
	draw_mask(fb, var, stride, text, colours[0], colours[1]);
	draw_mask(fb, var, stride, accent, colours[0], colours[2]);
}

static int usage(const char *name) {
	fprintf(stderr,
			"Usage: %s picture.jpeg\n"
			"       %s -m mask_dir background text accent   (colours as RRGGBB)\n"
			"Example:\n\t%s -m /etc/boot-logo 000000 efeff7 3584e4\n",
			name, name, name);
	return 2;
}

int main(int argc, char **argv) {
	bool masks = argc >= 2 && strcmp(argv[1], "-m") == 0;
	rgb_t colours[3];
	if (masks ? argc != 6 || !parse_colour(argv[3], &colours[0]) || !parse_colour(argv[4], &colours[1]) ||
					!parse_colour(argv[5], &colours[2])
			  : argc != 2) {
		return usage(argv[0]);
	}

	fb_fd = open(FB_DEV, O_RDWR | O_CLOEXEC);
	if (fb_fd < 0) {
		fprintf(stderr, "sonix_logo: %s: %s\n", FB_DEV, strerror(errno));
		return 1;
	}
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0 || ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) < 0) {
		fprintf(stderr, "sonix_logo: screen info: %s\n", strerror(errno));
		return 1;
	}
	if (var.bits_per_pixel < 16 || var.bits_per_pixel > 32 || var.bits_per_pixel % 8) {
		fprintf(stderr, "sonix_logo: %u bits per pixel is not supported\n", var.bits_per_pixel);
		return 1;
	}
	// the first page is all that is drawn on, and all that is mapped
	size_t page = (size_t)fix.line_length * var.yres;
	if (page == 0 || page > fix.smem_len) {
		fprintf(stderr, "sonix_logo: framebuffer smaller than the screen\n");
		return 1;
	}
	uint8_t *fb = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb == MAP_FAILED) {
		fprintf(stderr, "sonix_logo: mmap: %s\n", strerror(errno));
		return 1;
	}

	pthread_t blank_thread;
	bool threaded = pthread_create(&blank_thread, NULL, unblank, NULL) == 0;
	if (!threaded) {
		unblank(NULL);
	}

	bool drawn;
	if (masks) {
		char path[256];
		mask_t text, accent;
		snprintf(path, sizeof(path), "%s/text.pgm", argv[2]);
		drawn = read_mask(path, &text);
		snprintf(path, sizeof(path), "%s/accent.pgm", argv[2]);
		drawn = read_mask(path, &accent) && drawn;
		if (drawn) {
			draw_masks(fb, &var, (int)fix.line_length, &text, &accent, colours);
		}
		free(text.coverage);
		free(accent.coverage);
	} else {
		int w, h, comps;
		uint8_t *rgb = stbi_load(argv[1], &w, &h, &comps, 3);
		drawn = rgb != NULL;
		if (!rgb) {
			fprintf(stderr, "sonix_logo: %s: %s\n", argv[1], stbi_failure_reason());
		} else {
			draw(fb, &var, (int)fix.line_length, rgb, w, h);
			stbi_image_free(rgb);
		}
	}

	if (threaded) {
		pthread_join(blank_thread, NULL);
	}

	var.xoffset = 0;
	var.yoffset = 0;
	if (ioctl(fb_fd, FBIOPAN_DISPLAY, &var) < 0) {
		fprintf(stderr, "sonix_logo: pan display: %s\n", strerror(errno));
	}

	munmap(fb, page);
	close(fb_fd);
	return drawn ? 0 : 1;
}
