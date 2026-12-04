// sonix_logo: draws a JPEG on the screen, for the boot logo.
//
//     sonix_logo /etc/boot-logo/dark-theme-blue.jpeg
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
//     not cover is left as it was;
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
	// Opaque. At 32 bits the top byte is 0xFF even when the driver reports no
	// alpha channel, as cmd_jpeg_display and the player's own drawing write it.
	uint32_t alpha = var->transp.length ? ((1u << var->transp.length) - 1) << var->transp.offset
				   : bytes == 4		   ? 0xFF000000u
									   : 0;

	for (int y = 0; y < h; y++) {
		const uint8_t *s = rgb + ((size_t)(src_y + y) * img_w + src_x) * 3;
		uint8_t *d = fb + (size_t)(dst_y + y) * stride + (size_t)dst_x * bytes;
		for (int x = 0; x < w; x++, s += 3, d += bytes) {
			uint32_t p = alpha | channel(s[0], &var->red) | channel(s[1], &var->green) | channel(s[2], &var->blue);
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
	}
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "Usage: %s jpeg_path\nExample:\n\t%s /etc/logo.jpeg\n", argv[0], argv[0]);
		return 2;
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

	int w, h, comps;
	uint8_t *rgb = stbi_load(argv[1], &w, &h, &comps, 3);
	bool drawn = rgb != NULL;
	if (!rgb) {
		fprintf(stderr, "sonix_logo: %s: %s\n", argv[1], stbi_failure_reason());
	} else {
		draw(fb, &var, (int)fix.line_length, rgb, w, h);
		stbi_image_free(rgb);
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
