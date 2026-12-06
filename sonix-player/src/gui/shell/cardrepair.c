#include "cardrepair.h"

#include <pthread.h>
#include <stdint.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/gui.h"
#include "src/system/core/lang.h"
#include "src/system/device/power.h"

// Built on lv_layer_top() for each question and deleted with the answer: it is
// asked rarely, and at boot nothing else of the interface exists to reuse.
// Plain colours rather than the theme's, since at boot no theme is applied
// yet.

#define BUTTON_H 64
#define ACCENT lv_color_make(0x2f, 0x7d, 0xf6)
#define NEUTRAL lv_color_make(0x3a, 0x3a, 0x3c)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t answered_cond = PTHREAD_COND_INITIALIZER;
static lv_obj_t *overlay; // the question on the panel, LVGL thread only
static bool asking;		  // a question waits for its answer
static bool answer;

// The answer, once: the first of a tap and a cancel wins.
static void set_answer(bool repair) {
	pthread_mutex_lock(&lock);
	if (asking) {
		asking = false;
		answer = repair;
		pthread_cond_broadcast(&answered_cond);
	}
	pthread_mutex_unlock(&lock);
}

static void close_overlay(void) {
	if (overlay) {
		lv_obj_delete(overlay);
		overlay = NULL;
	}
}

static void button_cb(lv_event_t *e) {
	bool repair = lv_event_get_user_data(e) != NULL;
	close_overlay();
	set_answer(repair);
}

static void add_label(lv_obj_t *parent, const char *key, const lv_font_t *font, lv_color_t color) {
	lv_obj_t *label = lv_label_create(parent);
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(label, LV_PCT(100));
	lv_obj_set_style_text_font(label, font, 0);
	lv_obj_set_style_text_color(label, color, 0);
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(label, tr(key));
}

static void add_button(lv_obj_t *parent, const char *key, bool accent, bool repair) {
	lv_obj_t *btn = lv_button_create(parent);
	lv_obj_set_height(btn, BUTTON_H);
	lv_obj_set_flex_grow(btn, 1);
	lv_obj_set_style_radius(btn, 12, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_bg_color(btn, accent ? ACCENT : NEUTRAL, 0);
	lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
	lv_obj_add_event_cb(btn, button_cb, LV_EVENT_CLICKED, repair ? (void *)1 : NULL);

	lv_obj_t *label = lv_label_create(btn);
	lv_obj_set_style_text_font(label, &font_ui_24, 0);
	lv_obj_set_style_text_color(label, lv_color_white(), 0);
	lv_label_set_text(label, tr(key));
	lv_obj_center(label);
}

// The question on the panel. On the LVGL thread.
static void build(storage_repair_question_t question) {
	close_overlay();

	overlay = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(overlay);
	lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
	lv_obj_set_style_bg_color(overlay, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(overlay, 30, 0);
	lv_obj_set_style_pad_row(overlay, 16, 0);
	lv_obj_set_flex_flow(overlay, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(overlay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_clickable(overlay, true); // nothing beneath it takes a tap

	bool low = question == STORAGE_REPAIR_LOW_BATTERY;
	add_label(overlay, low ? "sd_card_repair_low_battery" : "sd_card_repair_ask", &font_ui_24_bold, lv_color_white());
	add_label(overlay, low ? "sd_card_repair_low_battery_note" : "sd_card_repair_ask_note", &font_ui_20,
			  lv_color_make(0xb0, 0xb0, 0xb0));

	lv_obj_t *buttons = lv_obj_create(overlay);
	lv_obj_remove_style_all(buttons);
	lv_obj_set_size(buttons, LV_PCT(100), BUTTON_H);
	lv_obj_set_style_pad_column(buttons, 12, 0);
	lv_obj_set_flex_flow(buttons, LV_FLEX_FLOW_ROW);
	if (low) {
		add_button(buttons, "ok", true, false);
	} else {
		add_button(buttons, "sd_card_repair_no", false, false);
		add_button(buttons, "sd_card_repair_yes", true, true);
	}
}

static bool begin(void) {
	pthread_mutex_lock(&lock);
	bool busy = asking;
	asking = !busy;
	pthread_mutex_unlock(&lock);
	return !busy;
}

bool cardrepair_ask_here(storage_repair_question_t question) {
	if (!begin()) {
		return false;
	}
	build(question);
	lv_refr_now(NULL);

	for (;;) {
		pthread_mutex_lock(&lock);
		bool waiting = asking;
		bool result = answer;
		pthread_mutex_unlock(&lock);
		if (!waiting) {
			close_overlay();
			lv_refr_now(NULL);
			return result;
		}
		uint32_t next = lv_timer_handler();
		usleep((next < 20 ? next : 20) * 1000);
	}
}

static void build_posted(void *user) {
	power_screen_on();
	pthread_mutex_lock(&lock);
	bool waiting = asking;
	pthread_mutex_unlock(&lock);
	if (waiting) { // not cancelled before it got here
		build((storage_repair_question_t)(intptr_t)user);
	}
}

static void close_posted(void *user) {
	(void)user;
	close_overlay();
}

bool cardrepair_ask_posted(storage_repair_question_t question) {
	if (!begin()) {
		return false;
	}
	if (!gui_post(build_posted, (void *)(intptr_t)question)) {
		set_answer(false);
	}

	pthread_mutex_lock(&lock);
	while (asking) {
		pthread_cond_wait(&answered_cond, &lock);
	}
	bool result = answer;
	pthread_mutex_unlock(&lock);
	return result;
}

void cardrepair_cancel(void) {
	pthread_mutex_lock(&lock);
	bool waiting = asking;
	pthread_mutex_unlock(&lock);
	if (!waiting) {
		return;
	}
	set_answer(false);
	gui_post(close_posted, NULL); // the card, if a tap has not taken it down
}
