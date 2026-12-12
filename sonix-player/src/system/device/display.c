#include "display.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/input.h>
#include <unistd.h>

#ifdef HOST_BUILD
#include <SDL2/SDL.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif

#ifndef HOST_BUILD
#include "lvgl/src/indev/lv_indev_private.h"
#endif
#include "src/system/core/config.h"
#include "src/system/core/panel.h"
#include "src/system/device/power.h"
#include "src/system/device/sysinfo.h"
#include "src/system/device/system.h"
#include "src/system/input/keymap.h"

// ---------------------------------------------------------------------------
// Kinetic scroll tuning.
//
// LVGL has kinetic scrolling of its own -- the list glides and brakes when the
// finger lifts -- but with the factory values it is barely noticeable on this
// screen. Two knobs, both per-indev:
//
//   * scroll_throw: the percentage the velocity drops on each frame of the
//     throw animation. The default 10 kills the glide in half a second; at 7
//     it lasts a little longer and travels about 1.4 times as far. Lower than
//     that, a flick sends a long list sailing past what was being looked for.
//   * scroll_limit: how many pixels the finger must move before LVGL calls it
//     a scroll rather than a tap. The default 10 is a lot on a 480x720 panel
//     and the scroll starts late; at 4 the list latches on immediately.
//
// Applied to both the device touch panel and the simulator mouse, so the two
// feel the same.
// ---------------------------------------------------------------------------

#define SCROLL_THROW_DECAY_PCT 7
#define SCROLL_START_LIMIT_PX 4

// ---------------------------------------------------------------------------
// A drag is not a tap.
// ---------------------------------------------------------------------------
//
// LVGL drops the click only when a scrollable container claimed the gesture.
// This drops it for every other drag too: an indev event callback remembers
// where the finger landed and, when SHORT_CLICKED or CLICKED arrives more than
// TAP_SLOP_PX away from there, lv_indev_stop_processing() keeps the object from
// receiving it. RELEASED still arrives, for the handlers that drive a drag.
//
// The distance is from the press point to the release point; the indev
// callback is not offered PRESSING, so the path in between is not seen.
#define TAP_SLOP_PX 12

// Called on every press before the pressed object hears of it (see
// display_set_press_hook).
static void (*press_hook)(void);

void display_set_press_hook(void (*hook)(void)) { press_hook = hook; }

static void tap_guard_cb(lv_event_t *e) {
	lv_indev_t *indev = lv_indev_active();
	if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
		return;
	}

	// One point for all pointers: there is only ever one pointer pressed.
	static lv_point_t press_at;

	lv_point_t p;
	lv_indev_get_point(indev, &p);

	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		press_at = p;
		if (press_hook) {
			press_hook();
		}
		return;
	}
	if (code != LV_EVENT_SHORT_CLICKED && code != LV_EVENT_CLICKED) {
		return;
	}

	int32_t dx = p.x - press_at.x;
	int32_t dy = p.y - press_at.y;
	if (dx * dx + dy * dy > TAP_SLOP_PX * TAP_SLOP_PX) {
		lv_indev_stop_processing(indev);
	}
}

static void tune_kinetic_scroll(lv_indev_t *indev) {
	if (!indev) {
		return;
	}
	lv_indev_set_scroll_throw(indev, SCROLL_THROW_DECAY_PCT);
	lv_indev_set_scroll_limit(indev, SCROLL_START_LIMIT_PX);
}

// Kinetic scrolling and the tap guard, for the touch panel and the simulator mouse.
static void tune_pointer(lv_indev_t *indev) {
	if (!indev) {
		return;
	}
	tune_kinetic_scroll(indev);
	lv_indev_add_event_cb(indev, tap_guard_cb, LV_EVENT_ALL, NULL);
}

// The panel of the player this binary was first written for, and what an
// unrecognised device-name falls back to.
#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 720

// The smallest panel the pages can be laid out on. Comfortably under either
// real one: this is not a size anybody should reach, it is the floor under
// which the arithmetic in the pages stops meaning anything.
#define PANEL_MIN_WIDTH 320
#define PANEL_MIN_HEIGHT 480

// The panel size for gui_config_t, in this order: SONIX_PANEL ("480x800"); the
// model named in system-info.json; the model whose panel exactly matches the
// framebuffer (fb_w/fb_h, 0 where there is none); SCREEN_WIDTH x SCREEN_HEIGHT.
// A framebuffer size that matches no model is never used: the pages subtract
// from these unsigned numbers, and an unexpected size wraps them.
void panel_size(int *width, int *height, int fb_w, int fb_h) {
	const sysinfo_model_t *model = sysinfo_model();
	if (!model && fb_w > 0 && fb_h > 0) {
		model = sysinfo_model_by_panel(fb_w, fb_h);
		if (model) {
			printf("panel: system-info.json names no known model; the framebuffer is %dx%d, the %s's panel\n",
				   fb_w, fb_h, model->name);
		}
	}
	*width = model ? model->panel_width : SCREEN_WIDTH;
	*height = model ? model->panel_height : SCREEN_HEIGHT;

	const char *env = getenv("SONIX_PANEL");
	int w = 0, h = 0;
	if (env && sscanf(env, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
		*width = w;
		*height = h;
	}

	// Whatever the answer came from, it has to be a panel this interface can be
	// laid out on. The pages subtract a title row and a bar from the height in
	// unsigned arithmetic, so anything shorter than that does not crowd the
	// layout, it wraps: the fallback is the only safe answer.
	if (*width < PANEL_MIN_WIDTH || *height < PANEL_MIN_HEIGHT) {
		printf("panel: %dx%d is too small to lay out, using %dx%d\n", *width, *height, SCREEN_WIDTH, SCREEN_HEIGHT);
		*width = SCREEN_WIDTH;
		*height = SCREEN_HEIGHT;
	}
}

#ifdef HOST_BUILD
static lv_display_t *host_display;

// The keyboard stands in for the buttons on the case.
//
// On the R3 Pro II the two skip keys arrive from the kernel swapped --
// NEXTSONG is the upper button and PREVIOUSSONG the lower one (see
// keymap_button_for_code) -- so the codes below are crossed to match what that
// device really sends. On the R1, whose one skip key sends NEXTSONG, B is that
// key and M stands for a previous key the R1 does not have.
static const struct {
	SDL_Keycode key;
	int code;
} HOST_BUTTONS[] = {
	{SDLK_p, KEY_POWER},		{SDLK_u, KEY_VOLUMEUP},		{SDLK_i, KEY_VOLUMEDOWN},
	{SDLK_b, KEY_NEXTSONG},		{SDLK_n, KEY_PLAYPAUSE},	{SDLK_m, KEY_PREVIOUSSONG},
};

static int host_key_watch(void *userdata, SDL_Event *event) {
	(void)userdata;
	if (event->type != SDL_KEYDOWN && event->type != SDL_KEYUP) {
		return 1;
	}
	if (event->key.repeat) {
		return 1;
	}
	for (size_t i = 0; i < sizeof(HOST_BUTTONS) / sizeof(HOST_BUTTONS[0]); i++) {
		if (HOST_BUTTONS[i].key == event->key.keysym.sym) {
			input_host_button(HOST_BUTTONS[i].code, event->type == SDL_KEYDOWN);
			break;
		}
	}
	return 1;
}

static lv_display_t *init_host_display(void) {
	int width = 0, height = 0;
	panel_size(&width, &height, 0, 0); // the window is made from it: nothing to ask

	lv_display_t *disp = lv_sdl_window_create(width, height);
	if (!disp) {
		fprintf(stderr, "Error: Failed to create SDL2 window\n");
		return NULL;
	}

	// Non-resizeable, which also makes tiling window managers float it.
	lv_sdl_window_set_resizeable(disp, false);

	// Flushing the backbuffers once here avoids the initial viewport shift.
	SDL_Renderer *renderer = (SDL_Renderer *)lv_sdl_window_get_renderer(disp);
	if (renderer) {
		SDL_RenderClear(renderer);	 // Clear backbuffer state
		SDL_RenderPresent(renderer); // Flush context out to Wayland surface
		SDL_Delay(50);				 // Brief pause to allow the compositor coordinates to settle
	}

	lv_indev_t *mouse = lv_sdl_mouse_create();
	if (mouse) {
		lv_indev_set_display(mouse, disp);
		tune_pointer(mouse);
	}

	host_display = disp;

	lv_indev_t *kbd = lv_sdl_keyboard_create();
	if (kbd) {
		lv_indev_set_display(kbd, disp);
	}

	SDL_AddEventWatch(host_key_watch, NULL);
	fprintf(stderr, "input: keyboard buttons -- p power, u vol+, i vol-, b prev, n play/pause, m next\n");

	return disp;
}

// No panel to re-arm on the host: the SDL window never blanks.
void display_wake_begin(lv_display_t *disp) { (void)disp; }
void display_wake_end(lv_display_t *disp) { (void)disp; }


// The touch panel on the simulator is the mouse inside the SDL window: there
// is no evdev node.
const char *panel_touch_device(void) { return NULL; }

// There is no framebuffer to read on the simulator, but the SDL renderer can
// be read back. The rest of the path is identical (same copy, same flash, same
// PNG writer); only the source of the pixels differs.
uint16_t *display_capture_frame(int *out_w, int *out_h) {
	SDL_Renderer *renderer = host_display ? (SDL_Renderer *)lv_sdl_window_get_renderer(host_display) : NULL;
	if (!renderer) {
		return NULL;
	}

	int w = 0, h = 0;
	if (SDL_GetRendererOutputSize(renderer, &w, &h) != 0 || w <= 0 || h <= 0) {
		return NULL;
	}

	// A single reused block, the same rule as the framebuffer version below,
	// so callers behave identically in both builds.
	static uint16_t *copy;
	static size_t copy_size;
	size_t want = (size_t)w * (size_t)h * sizeof(uint16_t);
	if (!copy || copy_size != want) {
		free(copy);
		copy = malloc(want);
		copy_size = copy ? want : 0;
	}
	if (!copy) {
		return NULL;
	}
	if (SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_RGB565, copy, w * (int)sizeof(uint16_t)) != 0) {
		fprintf(stderr, "fb: SDL_RenderReadPixels: %s\n", SDL_GetError());
		return NULL;
	}

	if (out_w) {
		*out_w = w;
	}
	if (out_h) {
		*out_h = h;
	}
	return copy;
}
#else
// ---------------------------------------------------------------------------
// Double-buffered framebuffer with page flipping.
//
// LVGL's stock fbdev driver memcpy()s every dirty area straight into the one
// visible buffer, so the panel scans out a half-updated frame and the
// interface tears whenever it moves. Here LVGL draws directly into the
// off-screen half of a double-height framebuffer, refr_sync_areas() keeps the
// two pages coherent, and the flush of the last area pans with
// FBIOPAN_DISPLAY, which the display driver latches on vsync. A framebuffer
// that cannot give two pages falls back to LVGL's plain driver.
// ---------------------------------------------------------------------------

static int fb_fd = -1;
static uint8_t *fb_mem;
static size_t fb_page_size;
static struct fb_var_screeninfo fb_var;

static void fb_pan_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
	(void)area;
	bool second_page = (px >= fb_mem + fb_page_size);

	if (lv_display_flush_is_last(disp)) {
		fb_var.yoffset = second_page ? fb_var.yres : 0;
		if (ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_var) < 0) {
			// One warning, not one per frame.
			static bool warned;
			if (!warned) {
				perror("fb: FBIOPAN_DISPLAY");
				warned = true;
			}
		}
	}
	lv_display_flush_ready(disp);
}

static lv_display_t *try_panned_display(void) {
	fb_fd = open("/dev/fb0", O_RDWR);
	if (fb_fd < 0) {
		perror("fb: /dev/fb0");
		return NULL;
	}

	struct fb_fix_screeninfo fix;
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &fb_var) < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0) {
		perror("fb: cannot read the screen info");
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}

	// Said out loud before anything is decided from it. The panel is the one
	// thing about this device the player cannot work out for itself, it is what
	// the whole interface is then laid out against, and it is the first thing
	// anyone needs when the interface does not appear.
	printf("fb: %ux%u (virtual %ux%u), %u bpp, stride %u, %u bytes of memory\n", fb_var.xres, fb_var.yres,
		   fb_var.xres_virtual, fb_var.yres_virtual, fb_var.bits_per_pixel, fix.line_length, fix.smem_len);

	// LVGL renders with a stride of xres * bytespp; a padded framebuffer line
	// would shear the picture, so refuse and fall back.
	uint32_t bytespp = fb_var.bits_per_pixel / 8;
	if (bytespp != 2 || fix.line_length != fb_var.xres * bytespp) {
		printf("fb: not 16 bits with a tight stride, so no page flipping\n");
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}

	// Ask for two pages.
	fb_var.yres_virtual = fb_var.yres * 2;
	fb_var.xres_virtual = fb_var.xres;
	fb_var.yoffset = 0;
	if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &fb_var) < 0) {
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}
	ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix); // smem_len may have been updated

	fb_page_size = (size_t)fix.line_length * fb_var.yres;
	if ((size_t)fix.smem_len < fb_page_size * 2) {
		printf("fb: %u bytes of memory is under the %zu two pages need, so no page flipping\n", fix.smem_len,
			   fb_page_size * 2);
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}

	fb_mem = mmap(NULL, fb_page_size * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_mem == MAP_FAILED) {
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}

	lv_display_t *disp = lv_display_create((int32_t)fb_var.xres, (int32_t)fb_var.yres);
	if (!disp) {
		munmap(fb_mem, fb_page_size * 2);
		close(fb_fd);
		fb_fd = -1;
		return NULL;
	}

	lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
	lv_display_set_buffers(disp, fb_mem, fb_mem + fb_page_size, (uint32_t)fb_page_size,
						   LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(disp, fb_pan_flush_cb);

	printf("fb: double-buffered, page flip on FBIOPAN_DISPLAY (%ux%u)\n", fb_var.xres, fb_var.yres);
	return disp;
}

// A copy of what the panel is showing right now.
//
// fb_var.yoffset says which of the two pages is on screen, and the flush
// updates it at every swap: zero is the first page, yres the second.
uint16_t *display_capture_frame(int *out_w, int *out_h) {
	if (!fb_mem || fb_page_size == 0) {
		return NULL; // plain fbdev fallback, no second page
	}

	// One block, kept for the life of the process instead of allocating one
	// per shot: nearly 700 KB contiguous, which is exactly the request malloc
	// refuses on this device while a decoder is open.
	//
	// The caller must not free it (see screenshot.c): the block stays here.
	static uint16_t *copy;
	static size_t copy_size;
	if (!copy || copy_size != fb_page_size) {
		free(copy);
		copy = malloc(fb_page_size);
		copy_size = copy ? fb_page_size : 0;
	}
	if (!copy) {
		fprintf(stderr, "fb: no memory for the screen copy (%zu bytes)\n", fb_page_size);
		return NULL;
	}

	const uint8_t *page = fb_mem + (fb_var.yoffset ? fb_page_size : 0);
	memcpy(copy, page, fb_page_size);

	if (out_w) {
		*out_w = (int)fb_var.xres;
	}
	if (out_h) {
		*out_h = (int)fb_var.yres;
	}
	return copy;
}

// ---------------------------------------------------------------------------
// Wake-from-blank kick (called by power.c around the wake repaint).
//
// The sysfs blank/unblank cycle tears down the panel's scan-out, and some
// drivers also reset the video mode -- which for the page-flipping display
// means losing the double-height virtual resolution, after which every
// FBIOPAN_DISPLAY to the second page fails and the panel stays black. So on
// wake the mode is put back explicitly (ACTIVATE_NOW | FORCE re-arms scan-out
// even when nothing changed) and the current page is re-panned. The plain
// fbdev fallback has its own mechanism: force_refresh makes its next flush
// issue the same re-arming FBIOPUT_VSCREENINFO.
//
// lv_linux_fbdev_set_force_refresh() must only be called on that fallback: on
// the page-flipping display it dereferences fbdev driver data the display does
// not have, and the SIGSEGV parks the process with the panel dark.
// ---------------------------------------------------------------------------

void display_wake_begin(lv_display_t *disp) {
	if (fb_fd >= 0) {
		fb_var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &fb_var) < 0) {
			perror("fb: FBIOPUT_VSCREENINFO (wake)");
		}
		if (ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_var) < 0) {
			perror("fb: FBIOPAN_DISPLAY (wake)");
		}
		return;
	}
	lv_linux_fbdev_set_force_refresh(disp, true);
}

void display_wake_end(lv_display_t *disp) {
	if (fb_fd >= 0) {
		return; // the wake repaint's own flush pans to the freshly drawn page
	}
	lv_linux_fbdev_set_force_refresh(disp, false);
}

// The node lv_evdev_create() actually opened. Remembered because the input
// threads must watch exactly that one instead of guessing: touch is event1 on
// this device, but the event0 fallback exists because that is not guaranteed.
static char fb_touch_node[32];

const char *panel_touch_device(void) { return fb_touch_node[0] ? fb_touch_node : NULL; }

// ---------------------------------------------------------------------------
// Taps that come and go between two reads
//
// LVGL's evdev driver drains the panel's queue on every read and keeps only
// where it ended. A tap that starts and ends while the GUI thread is busy --
// a page being built (gui.c, deferred pages), a long redraw -- ends "released"
// and LVGL never sees the press: the tap is simply lost.
//
// So the same panel is opened a second time, and that copy is drained here,
// on the GUI thread, just before LVGL drains its own: every event reaches
// both. When this side saw a finger go down and LVGL is about to report
// "released" without having reported the press, the press is handed to LVGL
// first, where the finger went down, and the release on the read straight
// after it (continue_reading), so the tap lands where it was made. Several
// taps in one busy stretch become one: a second tap would land on whatever
// the first one opened.
//
// Not while LVGL is waiting for a release (lv_indev_wait_release(): the
// panel coming back on, a list being reset under the finger): what was
// touched then is meant to be dropped.
// ---------------------------------------------------------------------------

static lv_indev_read_cb_t touch_evdev_read;
static int touch_latch_fd = -1;
static bool touch_reported_pressed;
static bool touch_release_owed;
static lv_point_t touch_owed_point;

// The second copy's own view of the finger.
static int32_t latch_x, latch_y;
static bool latch_down;
static bool latch_edge_open; // went down, position not complete until SYN_REPORT

// Drains the second copy; true when a finger went down since the last read,
// with where it went down in *press_at.
static bool latch_drain(lv_point_t *press_at) {
	bool pressed = false;
	struct input_event in;
	while (read(touch_latch_fd, &in, sizeof(in)) == (ssize_t)sizeof(in)) {
		bool down = latch_down;
		if (in.type == EV_ABS) {
			if (in.code == ABS_X || in.code == ABS_MT_POSITION_X) {
				latch_x = in.value;
			} else if (in.code == ABS_Y || in.code == ABS_MT_POSITION_Y) {
				latch_y = in.value;
			} else if (in.code == ABS_MT_TRACKING_ID) {
				down = in.value != -1;
			}
		} else if (in.type == EV_KEY && in.code == BTN_TOUCH) {
			down = in.value != 0;
		} else if (in.type == EV_SYN && in.code == SYN_REPORT && latch_edge_open) {
			press_at->x = latch_x;
			press_at->y = latch_y;
			latch_edge_open = false;
			pressed = true;
		}
		if (down && !latch_down) {
			latch_edge_open = true;
		}
		latch_down = down;
	}
	return pressed;
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
	if (touch_release_owed) {
		// The second half of a tap that was over before LVGL could see it.
		// The panel's queue is left for the next read.
		touch_release_owed = false;
		touch_reported_pressed = false;
		data->point = touch_owed_point;
		data->state = LV_INDEV_STATE_RELEASED;
		return;
	}

	bool waiting = indev->wait_until_release;
	lv_point_t press_at = {0, 0};
	bool went_down = touch_latch_fd >= 0 && latch_drain(&press_at);

	touch_evdev_read(indev, data);

	if (went_down && !waiting && !touch_reported_pressed && data->state == LV_INDEV_STATE_RELEASED) {
		data->point = press_at;
		data->state = LV_INDEV_STATE_PRESSED;
		data->continue_reading = true;
		touch_owed_point = press_at;
		touch_release_owed = true;
		touch_reported_pressed = true;
		return;
	}
	touch_reported_pressed = data->state == LV_INDEV_STATE_PRESSED;
}

static void keep_quick_taps(lv_indev_t *touch, const char *node) {
	touch_latch_fd = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (touch_latch_fd < 0) {
		perror("touch: second copy of the panel");
		return;
	}
	touch_evdev_read = touch->read_cb;
	lv_indev_set_read_cb(touch, touch_read_cb);
}

// The touch panel among /dev/input/event*.
//
// Its number is not fixed: it is the order the drivers probed in, and a touch
// controller that comes up late -- the R1's after a firmware update, with its
// loader script broken -- lands on a later one, while event1 goes to a key
// device. Opened as the pointer, that leaves a screen that looks frozen. So
// the panel is recognised by what it reports: absolute coordinates, and
// preferably the "direct" property a touchscreen sets (a touchpad does not).
// The cable remote, which also lives here, is never it.
//
// Waits up to TOUCH_PROBE_WAIT_MS for one to appear, in case it is still
// probing; false when none does.
#define TOUCH_PROBE_WAIT_MS 2000

static bool input_bit(const unsigned long *bits, int bit) {
	return (bits[bit / (8 * (int)sizeof(long))] >> (bit % (8 * (int)sizeof(long)))) & 1UL;
}

static bool find_touch_node(char *out, size_t out_size) {
	for (int waited = 0; waited <= TOUCH_PROBE_WAIT_MS; waited += 100) {
		int fallback = -1;
		for (int n = 0; n < 16; n++) {
			char node[32];
			snprintf(node, sizeof(node), "/dev/input/event%d", n);
			int fd = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
			if (fd < 0) {
				continue;
			}
			unsigned long types[(EV_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {0};
			unsigned long props[(INPUT_PROP_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {0};
			char name[64] = {0};
			bool abs = ioctl(fd, EVIOCGBIT(0, sizeof(types)), types) >= 0 && input_bit(types, EV_ABS);
			bool direct = ioctl(fd, EVIOCGPROP(sizeof(props)), props) >= 0 && input_bit(props, INPUT_PROP_DIRECT);
			ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
			close(fd);
			if (!abs || strncmp(name, "earpods_", 8) == 0) {
				continue;
			}
			if (direct) {
				snprintf(out, out_size, "%s", node);
				printf("input: %s is the touch panel (%s)\n", node, name);
				return true;
			}
			if (fallback < 0) {
				fallback = n;
			}
		}
		if (fallback >= 0) {
			snprintf(out, out_size, "/dev/input/event%d", fallback);
			printf("input: %s is the touch panel (absolute axes, no direct property)\n", out);
			return true;
		}
		usleep(100 * 1000);
	}
	fprintf(stderr, "input: no touch panel among the event devices\n");
	return false;
}

static lv_display_t *init_target_display(void) {
	// Tear-free page flipping when the framebuffer supports it...
	lv_display_t *disp = try_panned_display();

	// ...and LVGL's plain single-buffer driver when it does not.
	if (!disp) {
		fprintf(stderr, "fb: page flipping unavailable, falling back to the plain fbdev driver\n");
		disp = lv_linux_fbdev_create();
		if (!disp) {
			fprintf(stderr, "Error: Failed to create Linux framebuffer display\n");
			return NULL;
		}
		lv_linux_fbdev_set_file(disp, "/dev/fb0");
	}

	// The panel as the kernel describes it, not by its number; event1 and then
	// event0, as before, only when nothing answers to that description.
	char found[sizeof(fb_touch_node)];
	lv_indev_t *touch = NULL;
	if (find_touch_node(found, sizeof(found))) {
		touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, found);
		if (touch) {
			snprintf(fb_touch_node, sizeof(fb_touch_node), "%s", found);
		}
	}
	if (!touch) {
		touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, "/dev/input/event1");
		if (touch) {
			snprintf(fb_touch_node, sizeof(fb_touch_node), "%s", "/dev/input/event1");
		}
	}
	if (!touch) {
		fprintf(stderr, "Warning: Failed to open /dev/input/event1. Trying event0...\n");
		touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, "/dev/input/event0");
		if (touch) {
			snprintf(fb_touch_node, sizeof(fb_touch_node), "%s", "/dev/input/event0");
		}
	}

	if (touch) {
		lv_indev_set_display(touch, disp);
		tune_pointer(touch);
		keep_quick_taps(touch, fb_touch_node);
		printf("Touch screen input driver successfully registered.\n");
	} else {
		fprintf(stderr, "Warning: No touch input device found.\n");
	}

	return disp;
}
#endif

lv_display_t *display_init(void) {
#ifdef HOST_BUILD
	return init_host_display();
#else
	return init_target_display();
#endif
}
