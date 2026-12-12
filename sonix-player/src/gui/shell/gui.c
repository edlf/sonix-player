#include "gui.h"

#include <pthread.h>
#include <stdint.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/gui/library/browser.h"
#include "src/gui/nowplaying/coverflow.h"
#include "src/gui/settings/ccsettings.h"
#include "src/gui/bluetooth/airpodspage.h"
#include "src/gui/settings/appearance.h"
#include "src/gui/bluetooth/btaudio.h"
#include "src/gui/bluetooth/btsettings.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/settings/bootlogopage.h"
#include "src/gui/settings/kblayoutpage.h"
#include "src/gui/settings/devoptions.h"
#include "src/gui/settings/processespage.h"
#include "src/gui/settings/language.h"
#include "src/gui/library/libraryscan.h"
#include "src/gui/shell/lowbattery.h"
#include "src/gui/shell/main_menu.h"
#include "src/gui/library/medialist.h"
#include "src/gui/library/filespage.h"
#include "src/gui/library/imageview.h"
#include "src/gui/library/textview.h"
#include "src/gui/shell/popover.h"
#include "src/gui/nowplaying/trackmenu.h"
#include "src/gui/library/music.h"
#include "src/gui/audio/eqsettings.h"
#include "src/gui/audio/peqsettings.h"
#include "src/gui/audio/peqautoeq.h"
#include "src/gui/settings/remap.h"
#include "src/gui/settings/musicsettings.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/library/playlistpage.h"
#include "src/gui/settings/powersettings.h"
#include "src/gui/shell/powermenu.h"
#include "src/gui/shell/quickpanel.h"
#include "src/gui/bluetooth/btreceiverpage.h"
#include "src/gui/audio/dacpage.h"
#include "src/system/bluetooth/btreceiver.h"
#include "src/system/audio/usbdac.h"
#include "src/gui/library/search.h"
#include "src/gui/settings/settings.h"
#include "src/gui/settings/systempage.h"
#include "src/gui/shell/setupwifi.h"
#include "src/gui/shell/welcome.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/settings/timeset.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/gui/shell/topbar.h"
#include "src/gui/wireless/wifisettings.h"
#include "src/gui/wireless/wireless.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/device/system.h"
#include "src/system/device/usb.h"
#include "src/system/device/display.h"
#include "src/system/device/power.h"

#include "lvgl/lvgl.h"
#include "lvgl/src/display/lv_display_private.h"
#include "src/system/core/lang.h"

// Long enough for a whole sentence: a notice truncated mid-word is a puzzle
// rather than a warning.
typedef struct {
	char text[256];
	const lv_image_dsc_t *icon; // NULL for a plain notice
	lv_color_t icon_color;
} popup_event_t;

static lv_obj_t *popup_veil; // the dimmed screen behind the card
static lv_obj_t *popup;		 // the card itself, inside the veil
static lv_obj_t *popup_icon;
static lv_obj_t *popup_label;
static lv_timer_t *popup_timer;

// ---------------------------------------------------------------------------
// gui_post: the bridge from any thread onto the GUI thread.
//
// lv_async_call() is not that bridge: without LV_USE_OS (not enabled here) LVGL
// takes no lock, and lv_async_call appends a timer to the timer list -- the same
// list lv_timer_handler() is walking on the GUI thread at that moment. Two
// threads on one unlocked linked list dereference garbage sooner or later.
//
// This bridge is built to be crossed from outside: a queue behind its own
// POSIX mutex (not an LVGL one) and a single timer, created once by the GUI
// thread, that drains it. Posters never touch LVGL.
// ---------------------------------------------------------------------------

#define GUI_POST_MAX 32


typedef struct {
	void (*cb)(void *);
	void *user;
} gui_post_t;

static pthread_mutex_t post_lock = PTHREAD_MUTEX_INITIALIZER;
static gui_post_t post_ring[GUI_POST_MAX];
static int post_head;
static int post_count;
static lv_timer_t *post_timer;

// ---------------------------------------------------------------------------
// The doorbell
// ---------------------------------------------------------------------------
//
// The poster rings rather than the drainer polling. gui_post() writes a byte to
// an eventfd after enqueuing, and the main loop waits on that descriptor with
// poll() instead of sleeping with usleep(). An idle queue wakes nobody; a filled
// queue wakes the loop at once, so posted work runs as soon as poll() returns.
//
// A polling drain timer would also cap how long the main loop can sleep, because
// lv_timer_handler() returns the time until the next timer, keeping main.c's
// 250 ms cap out of reach.
//
// The timer stays, but slow (POST_TIMER_MS), as the safety net for an eventfd
// that could not be opened -- a kernel without it, or exhausted descriptors --
// and for a lost ring, which should not happen but must not be able to wedge
// the queue forever.
#define POST_TIMER_MS 1000

// Timer period when there is no doorbell: back to polling.
#define POST_TIMER_FALLBACK_MS 30

static int post_wake_fd = -1;

int gui_post_wake_fd(void) { return post_wake_fd; }

void gui_post_service(void) {
	// The doorbell rang, but the drain timer is a second from expiring, so
	// without this the posted work would sit there. Marking it ready runs it on
	// the next pass of lv_timer_handler(), which is immediate, and this is the
	// only way to touch the timer from the GUI thread, where this runs.
	if (post_timer) {
		lv_timer_ready(post_timer);
	}
}

bool gui_post(void (*cb)(void *), void *user) {
	if (!cb) {
		return false;
	}
	bool queued = false;
	pthread_mutex_lock(&post_lock);
	if (post_count < GUI_POST_MAX) {
		post_ring[(post_head + post_count) % GUI_POST_MAX] = (gui_post_t){cb, user};
		post_count++;
		queued = true;
	} else {
		// Full: drop it and say so. A lost notice beats an unbounded queue
		// while the GUI is stalled.
		fprintf(stderr, "gui: message queue full, dropping one\n");
	}
	pthread_mutex_unlock(&post_lock);

	// Outside the lock: the write is one byte to a non-blocking eventfd, but a
	// poster must not hold the lock a moment longer than needed -- it is almost
	// always a thread that has just finished a long job the GUI may want at once.
	if (queued && post_wake_fd >= 0) {
		uint64_t one = 1;
		ssize_t ignored = write(post_wake_fd, &one, sizeof(one));
		(void)ignored;
	}
	return queued;
}

static void post_drain_cb(lv_timer_t *timer) {
	(void)timer;

	// Reading the eventfd clears its counter. It happens here rather than in the
	// main loop so it also applies when the safety-net timer did the waking, and
	// the queue is drained exactly once either way.
	if (post_wake_fd >= 0) {
		uint64_t drained;
		ssize_t ignored = read(post_wake_fd, &drained, sizeof(drained));
		(void)ignored;
	}

	for (;;) {
		pthread_mutex_lock(&post_lock);
		if (post_count == 0) {
			pthread_mutex_unlock(&post_lock);
			return;
		}
		gui_post_t entry = post_ring[post_head];
		post_head = (post_head + 1) % GUI_POST_MAX;
		post_count--;
		pthread_mutex_unlock(&post_lock);

		// Outside the lock: the callback may post in turn.
		entry.cb(entry.user);
	}
}

// The dimmed screen every notice card sits on: black at 60%, no drop shadow
// anywhere. Dimming the page separates the card from it without drawing a dark
// smear around the corners that reads as a border.
//
// `dismissable` decides whether it eats taps and stops there (the pairing
// notice, which has to stay until the headphones are up) or whether the caller
// hangs a click handler on it.
static lv_obj_t *veil_create(bool dismissable) {
	(void)dismissable; // both kinds swallow taps; only the handler differs

	lv_obj_t *veil = lv_obj_create(lv_layer_top());
	lv_obj_set_hidden(veil, true);
	lv_obj_set_size(veil, lv_pct(100), lv_pct(100));
	lv_obj_set_pos(veil, 0, 0);
	lv_obj_set_style_bg_color(veil, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(veil, LV_OPA_60, 0);
	lv_obj_set_style_border_width(veil, 0, 0);
	lv_obj_set_style_radius(veil, 0, 0);
	lv_obj_set_style_shadow_width(veil, 0, 0);
	lv_obj_set_style_pad_all(veil, 0, 0);
	lv_obj_set_scrollable(veil, false);
	lv_obj_set_clickable(veil, true);
	return veil;
}

static void popup_dismiss(void) {
	if (popup_veil) {
		lv_obj_set_hidden(popup_veil, true);
	}

	lv_timer_reset(popup_timer);
	lv_timer_pause(popup_timer);
}

static void popup_hide_cb(lv_timer_t *timer) {
	(void)timer;
	popup_dismiss();
}

// A tap anywhere off the card takes the notice away without waiting out the
// three seconds. Taps on the card itself do not get here: it is clickable, so
// it swallows them.
static void popup_veil_cb(lv_event_t *e) {
	(void)e;
	popup_dismiss();
}

static void popup_show_icon(const char *text, const lv_image_dsc_t *icon, lv_color_t color) {
	if (!popup) {
		fprintf(stderr, "popup_show_icon() was called, but popup is not initialized. this is unexpected...");
		return;
	}

	// A glyph over the sentence, for the notices that are about a thing rather
	// than about a failure: the headphones for "the volume lives over there".
	if (popup_icon) {
		if (icon) {
			lv_image_set_src(popup_icon, icon);
			lv_obj_set_style_image_recolor(popup_icon, color, 0);
			lv_obj_set_style_image_recolor_opa(popup_icon, LV_OPA_COVER, 0);
			lv_obj_set_hidden(popup_icon, false);
		} else {
			lv_obj_set_hidden(popup_icon, true);
		}
	}

	lv_label_set_text(popup_label, tr(text));
	// The card grows to whatever it has to say, rather than being a fixed box
	// a longer message spills out of.
	lv_obj_update_layout(popup);
	lv_obj_center(popup);
	lv_obj_move_foreground(popup_veil);
	lv_obj_set_hidden(popup_veil, false);
	lv_timer_reset(popup_timer);
	lv_timer_resume(popup_timer);
}

static void popup_async_cb(void *user_data) {
	popup_event_t *ev = user_data;

	popup_show_icon(ev->text, ev->icon, ev->icon_color);

	free(ev);
}

static void popup_notify(const char *text, const lv_image_dsc_t *icon, lv_color_t color) {
	popup_event_t *ev = malloc(sizeof(*ev));
	if (!ev) {
		return;
	}

	strncpy(ev->text, text, sizeof(ev->text) - 1);
	ev->text[sizeof(ev->text) - 1] = '\0';
	ev->icon = icon;
	ev->icon_color = color;
	// gui_post rather than lv_async_call: popups arrive from any thread
	// (bluetooth, usb), and lv_async_call from off the GUI
	// thread corrupts the timer list. See gui_post.
	gui_post(popup_async_cb, ev);
}

void gui_notify_popup(const char *text) { popup_notify(text, NULL, lv_color_black()); }

bool gui_card_available(void) {
	if (usb_storage_active()) {
		return false;
	}
	// Not the block device name: that is remembered from the last card and
	// survives the card being pulled out.
	return storage_card_attached();
}

void gui_notify_no_card(void) { gui_notify_popup(usb_storage_active() ? "usb_storage_shared" : "sd_card_missing"); }

void gui_notify_popup_icon(const char *text, const lv_image_dsc_t *icon, lv_color_t color) {
	popup_notify(text, icon, color);
}

// ---------------------------------------------------------------------------
// The modal: a notice that stays until whatever it is about is over
//
// The popup above is a three-second toast. Some things take longer -- bringing
// headphones up takes the better part of half a minute -- and a toast that says
// "pairing" and then vanishes says nothing about what came of it.
//
// So this one has no timer. It goes up, and it comes down when the caller says
// so. The backdrop swallows taps deliberately: while a pairing is in flight
// there is nothing useful to tap.
// ---------------------------------------------------------------------------

static lv_obj_t *modal_backdrop;
static lv_obj_t *modal_icon;
static lv_obj_t *modal_title;
static lv_obj_t *modal_subtitle;
static lv_obj_t *modal_bar;

void gui_modal_show(const lv_image_dsc_t *icon, lv_color_t color, const char *title, const char *subtitle) {
	if (!modal_backdrop) {
		return;
	}

	if (icon) {
		lv_image_set_src(modal_icon, icon);
		lv_obj_set_style_image_recolor(modal_icon, color, 0);
		lv_obj_set_style_image_recolor_opa(modal_icon, LV_OPA_COVER, 0);
		lv_obj_set_hidden(modal_icon, false);
	} else {
		lv_obj_set_hidden(modal_icon, true);
	}

	lv_label_set_text(modal_title, title ? tr(title) : "");

	if (subtitle && subtitle[0]) {
		lv_label_set_text(modal_subtitle, tr(subtitle));
		lv_obj_set_hidden(modal_subtitle, false);
	} else {
		lv_obj_set_hidden(modal_subtitle, true);
	}

	// Every modal starts without one: a bar left over from the last job would
	// sit at whatever share that one reached.
	gui_modal_progress(-1);

	lv_obj_move_foreground(modal_backdrop);
	lv_obj_set_hidden(modal_backdrop, false);
}

void gui_modal_progress(int percent) {
	if (!modal_bar) {
		return;
	}
	if (percent < 0) {
		lv_obj_set_hidden(modal_bar, true);
		return;
	}
	lv_obj_set_hidden(modal_bar, false);
	// No animation: the value arrives several times a second already, and an
	// animation between two of them only makes the bar lag behind the work.
	lv_bar_set_value(modal_bar, percent > 100 ? 100 : percent, LV_ANIM_OFF);
}

void gui_modal_hide(void) {
	if (modal_backdrop) {
		lv_obj_set_hidden(modal_backdrop, true);
	}
}

bool gui_modal_visible(void) {
	return modal_backdrop && !lv_obj_is_hidden(modal_backdrop);
}

static bool tree_holds(const lv_obj_t *parent, const lv_obj_t *obj) {
	uint32_t count = lv_obj_get_child_count(parent);
	for (uint32_t i = 0; i < count; i++) {
		lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
		if (child == obj || tree_holds(child, obj)) {
			return true;
		}
	}
	return false;
}

// The screens, which include the top, system and bottom layers, are reached
// through the private display struct: LVGL has no public way to list them.
bool gui_obj_alive(const lv_obj_t *obj) {
	if (!obj) {
		return false;
	}
	for (lv_display_t *disp = lv_display_get_next(NULL); disp; disp = lv_display_get_next(disp)) {
		for (uint32_t i = 0; i < disp->screen_cnt; i++) {
			if (disp->screens[i] == obj || tree_holds(disp->screens[i], obj)) {
				return true;
			}
		}
	}
	return false;
}

static void modal_init(gui_config_t *cfg) {
	// No click handler on this one: it is the notice that has to stay until
	// what it is about is finished, so a stray tap must not take it away.
	modal_backdrop = veil_create(false);

	lv_obj_t *card = lv_obj_create(modal_backdrop);
	lv_obj_set_width(card, cfg->screen_width - 4 * cfg->padding);
	lv_obj_set_height(card, LV_SIZE_CONTENT);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_style_radius(card, 0, 0);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_shadow_width(card, 0, 0);
	lv_obj_set_style_pad_all(card, 26, 0);
	lv_obj_set_style_pad_row(card, 14, 0);
	lv_obj_set_scrollable(card, false);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_center(card);

	modal_icon = lv_image_create(card);
	lv_image_set_src(modal_icon, &icon_bluetooth_connecting);
	lv_obj_add_style(modal_icon, &theme_style_icon, 0);

	modal_title = lv_label_create(card);
	lv_obj_set_width(modal_title, lv_pct(100));
	lv_label_set_long_mode(modal_title, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(modal_title, &theme_style_text, 0);
	lv_obj_set_style_text_font(modal_title, &font_ui_24, 0);
	lv_obj_set_style_text_align(modal_title, LV_TEXT_ALIGN_CENTER, 0);

	modal_subtitle = lv_label_create(card);
	lv_obj_set_width(modal_subtitle, lv_pct(100));
	lv_label_set_long_mode(modal_subtitle, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(modal_subtitle, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(modal_subtitle, &font_ui_20, 0);
	lv_obj_set_style_text_align(modal_subtitle, LV_TEXT_ALIGN_CENTER, 0);

	// Hidden until something asks for it, and hidden rather than absent so a
	// job that has a length does not have to build one mid-flight.
	modal_bar = lv_bar_create(card);
	lv_obj_set_width(modal_bar, lv_pct(100));
	lv_obj_set_height(modal_bar, 8);
	lv_bar_set_range(modal_bar, 0, 100);
	lv_bar_set_value(modal_bar, 0, LV_ANIM_OFF);
	lv_obj_set_style_radius(modal_bar, 0, 0);
	lv_obj_set_style_radius(modal_bar, 0, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(modal_bar, theme()->accent, LV_PART_INDICATOR);
	lv_obj_set_hidden(modal_bar, true);
}

// --- notifications from the button threads ---

static void key_async_cb(void *user_data) {
	gui_key_t key = (gui_key_t)(uintptr_t)user_data;
	gui_pages_build_all();

	// The side keys act on the local transport, and there are states in which
	// that transport is not what the device is doing. Pressing them then does
	// not do nothing -- it starts a local track underneath whatever is actually
	// going on, which is worse than nothing.
	if (usbdac_is_active()) {
		return;
	}

	// Receiver mode is the exception, and the only one: the press still means
	// what it says, it just has somewhere else to go. The music is on the phone
	// at the other end, so the key is sent there over AVRCP -- which is exactly
	// what a pair of headphones does with its own buttons, and this device is
	// the headphones now.
	switch (key) {
	case GUI_KEY_PLAY_PAUSE:
		if (btreceiver_key(BTRECEIVER_PLAY_PAUSE)) {
			return;
		}
		break;
	case GUI_KEY_NEXT:
		if (btreceiver_key(BTRECEIVER_NEXT)) {
			return;
		}
		break;
	case GUI_KEY_PREV:
		if (btreceiver_key(BTRECEIVER_PREV)) {
			return;
		}
		break;
	}

	switch (key) {
	case GUI_KEY_PLAY_PAUSE:
		player_key_play_pause();
		break;
	case GUI_KEY_NEXT:
		player_key_next();
		break;
	case GUI_KEY_PREV:
		player_key_prev();
		break;
	}
}

// gui_post, not lv_async_call: this arrives from the AVRCP reader thread that
// system.c starts for a connected Bluetooth remote. lv_async_call appends to
// the timer list the GUI thread is walking, unlocked -- see the bridge at the
// top of this file. The same list carries the player's progress timer, the one
// that advances the queue when a track ends.
void gui_notify_key(gui_key_t key) { gui_post(key_async_cb, (void *)(uintptr_t)key); }

static void volume_async_cb(void *user_data) {
	int percent = (int)(intptr_t)user_data;
	topbar_refresh_volume(percent);
}

// From the AVRCP reader thread and from btvolume when the headphones move the
// level themselves, so across the bridge like the key above.
void gui_notify_volume(int percent) { gui_post(volume_async_cb, (void *)(intptr_t)percent); }

static void power_menu_async_cb(void *unused) {
	(void)unused;
	gui_pages_build_all();
	powermenu_show();
}

void gui_notify_power_menu(void) { gui_post(power_menu_async_cb, NULL); }


// ---------------------------------------------------------------------------
// Deferred pages
//
// Building every page before the first frame took 2.6 s of the boot on the
// R1, for pages nobody sees at boot. The pages in this list are built after
// the first frame instead, one per pass of the main loop, in the order they
// were always built in (several point at pages built before them).
//
// Nothing a tap or a key reaches may find a page missing, so the first touch
// press (display_set_press_hook) and the first key or power-menu request
// build whatever is left, all at once, before they are acted on. A tap made
// while a page is being built never reaches LVGL as a tap: the touch driver
// reads the panel's queue and keeps only its last state.
//
// What a page's init does beyond its own widgets has to happen at start-up,
// so it does not live in the init: musicsettings_apply_at_boot() and
// settings_apply_at_boot(). The code that reaches into a page from outside
// (the player, the library scan, the control centre) leaves a page that has
// not been built alone, as it already did for the window before gui_init
// finished.
// ---------------------------------------------------------------------------

typedef struct {
	const char *name;
	void (*init)(gui_config_t *cfg);
} deferred_page_t;

static const deferred_page_t deferred_pages[] = {
	{"music", music_init},
	// The wireless section's pages: btaudio and the AirPods page are built at
	// start-up (btaudio's routing watch runs whether or not the page is open).
	{"wifisettings", wifisettings_init},
	{"btreceiverpage", btreceiverpage_init},
	{"btsettings", btsettings_init},
	{"wireless", wireless_init},
	{"dacpage", dacpage_init},
	// After dacpage: the More section points at its page.
	{"textview", textview_init},   // before filespage: a text file tapped there opens here
	{"imageview", imageview_init}, // likewise, for a picture
	{"filespage", filespage_init},
	// remap before settings: the key-remap row carries the pointer to its
	// screen, which has to exist already. The control centre's order page is
	// reached from the same page and has to exist for the same reason.
	{"remap", remap_init},
	{"ccsettings", ccsettings_init},
	{"kblayoutpage", kblayoutpage_init}, // the keyboard-language row on the same page
	{"settings", settings_init},
	{"devoptions", devoptions_init},
	{"processespage", processespage_init}, // the processes page the devoptions entry opens
	// after devoptions: the system entry opens the page that can unlock it
	{"systempage", systempage_init},
	{"bootlogopage", bootlogopage_init}, // before appearance: its row carries the screen
	{"appearance", appearance_init},
	{"language", language_init},
	{"eqsettings", eqsettings_init},   // before musicsettings: the equalizer page hangs its gear off it
	{"peqsettings", peqsettings_init}, // the parametric page hangs its preset screen off the gear
	{"peqautoeq", peqautoeq_init},	   // the waveform entry on that page searches AutoEq profiles
	{"musicsettings", musicsettings_init},
	{"search", search_init},
	{"medialist", medialist_init},
	{"playlistpage", playlistpage_init},
	{"trackmenu", trackmenu_init},
};

#define DEFERRED_PAGE_COUNT (sizeof(deferred_pages) / sizeof(deferred_pages[0]))

static gui_config_t *deferred_cfg;
static size_t deferred_next = DEFERRED_PAGE_COUNT; // nothing pending until gui_init
static lv_timer_t *deferred_timer;
static bool deferred_first_frame_done;
static bool deferred_building;
static uint64_t deferred_started_ms;

// Where on the top layer the deferred pages' own overlays go: under the
// control centre, the popover, the power menu and the rest of the chrome
// gui_init creates after them, where they sat when they were built first.
static uint32_t deferred_top_index;

static uint64_t deferred_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

bool gui_pages_pending(void) { return deferred_next < DEFERRED_PAGE_COUNT; }

static void deferred_build_next(void) {
	const deferred_page_t *page = &deferred_pages[deferred_next++];

	lv_obj_t *top = lv_layer_top();
	uint32_t before = lv_obj_get_child_count(top);
	page->init(deferred_cfg);
	uint32_t after = lv_obj_get_child_count(top);
	for (uint32_t i = before; i < after; i++) {
		// Each new child is appended at the end: take it from there.
		lv_obj_t *child = lv_obj_get_child(top, (int32_t)i);
		lv_obj_move_to_index(child, (int32_t)deferred_top_index++);
	}

	if (!gui_pages_pending()) {
		if (deferred_timer) {
			lv_timer_delete(deferred_timer);
			deferred_timer = NULL;
		}
		printf("gui: %u pages built after the first frame, in %llu ms\n", (unsigned)DEFERRED_PAGE_COUNT,
			   (unsigned long long)(deferred_now_ms() - deferred_started_ms));
	}
}

void gui_pages_build_all(void) {
	// A press that lands while a page is being built (its init can run a timer
	// handler of its own) waits for the build already under way.
	if (deferred_building || !gui_pages_pending()) {
		return;
	}
	deferred_building = true;
	size_t left = DEFERRED_PAGE_COUNT - deferred_next;
	uint64_t t0 = deferred_now_ms();
	while (gui_pages_pending()) {
		deferred_build_next();
	}
	printf("gui: the last %u pages built at once for a press, in %llu ms\n", (unsigned)left,
		   (unsigned long long)(deferred_now_ms() - t0));
	deferred_building = false;
}

// One page per pass of the main loop. The first pass only lets the frame go
// out: this timer is newer than the display's refresh timer, so it runs ahead
// of it in the same pass.
//
// A page creates timers of its own, and a new timer makes lv_timer_handler()
// start its list over within the same pass. This timer's last run is stamped
// before its callback, so after a 300 ms build it would be due again at once
// and the whole list would be built in one pass, with no redraw and no touch
// read in between. Reset after the build, it waits out its period instead.
#define DEFERRED_PERIOD_MS 20

static void deferred_timer_cb(lv_timer_t *timer) {
	if (!deferred_first_frame_done) {
		deferred_first_frame_done = true;
		return;
	}
	if (deferred_building || !gui_pages_pending()) {
		return;
	}
	deferred_building = true;
	deferred_build_next();
	deferred_building = false;
	if (gui_pages_pending()) {
		lv_timer_reset(timer);
	}
}

static void deferred_pages_start(gui_config_t *cfg) {
	deferred_cfg = cfg;
	deferred_next = 0;
	deferred_started_ms = deferred_now_ms();
	display_set_press_hook(gui_pages_build_all);
	deferred_timer = lv_timer_create(deferred_timer_cb, DEFERRED_PERIOD_MS, NULL);
}

void gui_init(gui_config_t *cfg) {
	// Colours first: every screen below styles itself from the active palette.
	theme_init();

	// The player sheet is parked off the right edge of the top layer, which
	// makes that layer scrollable unless told otherwise -- and then a sideways
	// drag scrolls the whole layer, taking the status bar and the floating back
	// button along with it.
	lv_obj_set_scrollable(lv_layer_top(), false);
	lv_obj_set_scrollbar_mode(lv_layer_top(), LV_SCROLLBAR_MODE_OFF);

	main_menu_screen = lv_obj_create(NULL);
	music_screen = lv_obj_create(NULL);
	player_screen = lv_obj_create(lv_layer_top()); // a sheet, not a page: see player.h
	browser_screen = lv_obj_create(NULL);
	settings_screen = lv_obj_create(NULL);
	devoptions_screen = lv_obj_create(NULL);
	processespage_screen = lv_obj_create(NULL);
	systempage_screen = lv_obj_create(NULL);
	sysinfo_screen = lv_obj_create(NULL);
	libraryscan_screen = lv_obj_create(NULL);
	musicsettings_screen = lv_obj_create(NULL);
	audiosettings_screen = lv_obj_create(NULL);
	powersettings_screen = lv_obj_create(NULL);
	appearance_screen = lv_obj_create(NULL);
	language_screen = lv_obj_create(NULL);
	medialist_screen = lv_obj_create(NULL);
	medialist_tracks_screen = lv_obj_create(NULL);
	medialist_albums_screen = lv_obj_create(NULL);
	queue_screen = lv_obj_create(NULL);
	details_screen = lv_obj_create(NULL);
	wireless_screen = lv_obj_create(NULL);
	dacpage_screen = lv_obj_create(NULL);
	wifisettings_screen = lv_obj_create(NULL);
	btsettings_screen = lv_obj_create(NULL);
	btaudio_screen = lv_obj_create(NULL);
	btreceiverpage_screen = lv_obj_create(NULL);
	airpodspage_screen = lv_obj_create(NULL);
	filespage_screen = lv_obj_create(NULL);
	textview_screen = lv_obj_create(NULL);
	imageview_screen = lv_obj_create(NULL);

	// Persistent topbar that stays above every screen.
	topbar_init(cfg);

	// Persistent back button that hides when on the main page
	back_btn_init(cfg);

	main_menu_init(cfg);

	// Built now, before the first frame: what the main menu shows or slides in
	// (the player sheet and its cover flow), the browser (it starts its reader
	// thread), the library scan (its boot check is a timer), btaudio (its
	// routing watch runs whether or not the page is open) and the AirPods page
	// btaudio's row points at. Every other page is in deferred_pages, above.
	coverflow_init(cfg);
	airpodspage_init(cfg); // before btaudio: its AirPods row points at this page
	btaudio_init(cfg);
	player_init(cfg);
	browser_init(cfg);
	libraryscan_init(cfg);

	// What the deferred pages hold for the audio side and the keys, applied
	// now rather than when they are built.
	musicsettings_apply_at_boot();
	settings_apply_at_boot();

	// The leftward swipe that pulls the player in works on the browsing pages
	// -- menu, library lists, file browser -- but NOT on the settings pages
	// nor on the queue: there a stray horizontal drag would yank the player
	// over what is being adjusted or read.
	lv_obj_t *const player_swipe_screens[] = {
		main_menu_screen,		 music_screen,		browser_screen,		medialist_screen,
		// details_screen is deliberately absent: its page is reached FROM the
		// player, so dragging it sideways to go back into the player would be
		// one gesture doing two contradictory things. The back swipe is the
		// only way out of it.
		medialist_tracks_screen, medialist_albums_screen, wireless_screen,
	};
	for (size_t i = 0; i < sizeof(player_swipe_screens) / sizeof(player_swipe_screens[0]); i++) {
		player_sheet_attach_drag(player_swipe_screens[i], true);
	}

	// The rightward swipe-back works everywhere a page can go back from,
	// settings and queue included. The scan pages stay out -- their only
	// exits are their own buttons -- and the handler itself skips the main
	// menu.
	lv_obj_t *const back_swipe_screens[] = {
		main_menu_screen, music_screen,			browser_screen,	  settings_screen,
		devoptions_screen, processespage_screen, musicsettings_screen, audiosettings_screen, powersettings_screen, appearance_screen,
		language_screen,
		medialist_screen,  medialist_tracks_screen, medialist_albums_screen,
		queue_screen,	  details_screen,
		wireless_screen,
		wifisettings_screen,
		btsettings_screen, btaudio_screen,	 airpodspage_screen,
	};
	for (size_t i = 0; i < sizeof(back_swipe_screens) / sizeof(back_swipe_screens[0]); i++) {
		switcher_attach_back_gesture(back_swipe_screens[i]);
	}

	deferred_top_index = lv_obj_get_child_count(lv_layer_top());
	quickpanel_init(cfg); // above the pages, under the popover/power menu
	popover_init(); // last: its veil must sit above the other top-layer chrome
	powersettings_init(cfg);
	confirm_init(cfg);
	toast_init(cfg);
	lowbattery_init(cfg);

	// The notice card: the interface's card style, wrapping, and only as tall
	// as what it has to say.
	//
	// It sits on a veil rather than floating over the page on a drop shadow:
	// black at 60%, the same one the confirmation dialog uses, so a notice reads
	// as a notice across the whole interface. The veil is also what makes "tap
	// anywhere else to dismiss" possible.
	popup_veil = veil_create(true);
	lv_obj_add_event_cb(popup_veil, popup_veil_cb, LV_EVENT_CLICKED, NULL);

	popup = lv_obj_create(popup_veil);
	lv_obj_set_width(popup, cfg->screen_width - 4 * cfg->padding);
	lv_obj_set_height(popup, LV_SIZE_CONTENT);
	lv_obj_add_style(popup, &theme_style_card, 0);
	lv_obj_set_style_radius(popup, 0, 0);
	lv_obj_set_style_border_width(popup, 0, 0);
	lv_obj_set_style_shadow_width(popup, 0, 0);
	lv_obj_set_style_pad_all(popup, 22, 0);
	lv_obj_set_scrollable(popup, false);
	lv_obj_set_clickable(popup, true); // so a tap on the card is not a tap outside
	lv_obj_set_flex_flow(popup, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(popup, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(popup, 12, 0);
	lv_obj_center(popup);

	popup_icon = lv_image_create(popup);
	lv_image_set_src(popup_icon, &icon_headphones_big);
	lv_obj_add_style(popup_icon, &theme_style_icon, 0);
	lv_obj_set_hidden(popup_icon, true);

	popup_label = lv_label_create(popup);
	lv_obj_set_width(popup_label, lv_pct(100));
	lv_label_set_long_mode(popup_label, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(popup_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(popup_label, &font_ui_22, 0);
	lv_obj_set_style_text_align(popup_label, LV_TEXT_ALIGN_CENTER, 0);

	// Three seconds: long enough to read a whole sentence, not just a two-word
	// notice.
	popup_timer = lv_timer_create(popup_hide_cb, 3000, NULL);
	lv_timer_pause(popup_timer); // nothing to hide until a notice is shown

	// The gui_post doorbell and the timer that drains it, created here, once, on
	// the GUI thread, because the timer is the only piece of LVGL in the whole
	// bridge. See POST_TIMER_MS: with the doorbell the timer is only a safety
	// net and can run slow; without it, it has to go back to polling
	// thirty-three times a second.
	//
	// EFD_NONBLOCK because neither poster nor drainer can afford to block here.
	post_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (post_wake_fd < 0) {
		perror("gui: eventfd");
	}
	post_timer = lv_timer_create(post_drain_cb, post_wake_fd >= 0 ? POST_TIMER_MS : POST_TIMER_FALLBACK_MS, NULL);

	// The other kind of notice: the one that stays until it is over.
	modal_init(cfg);

	// Volume HUD and the power menu, both above every page.
	powermenu_init(cfg);

	// On a first boot the clock panel comes straight up over everything else:
	// with no network and an RTC that has never been written, the player has no
	// way to know the time, and nothing it timestamps can be trusted until it
	// does.
	timeset_init(cfg);

	// A player that has never run asks two questions, in this order: which
	// language, then what time it is. That way the clock panel is already in
	// the language just chosen -- and being asked to dial in a date in a
	// language you cannot read is a poor way to meet a device. Confirming the
	// language brings the clock up itself, so the two only chain here on the
	// path where the language has already been answered before.
	welcome_init(cfg);
	setupwifi_init(cfg); // the step between the language and the clock

	deferred_pages_start(cfg);

	// Ahead of everything else, and only on a device that has never been booted:
	// the greeting. Its button opens the language picker itself, which in turn
	// opens the clock, so only the first door is entered from here. Those pages
	// have to exist first.
	if (language_needed()) {
		gui_pages_build_all();
		welcome_show_first_boot();
	} else if (timeset_needed()) {
		gui_pages_build_all();
		timeset_show();
	}

	switch_screen(main_menu_screen);
}
