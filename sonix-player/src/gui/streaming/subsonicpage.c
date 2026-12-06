#include "subsonicpage.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl/lvgl.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/spinner.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/gui/wireless/wifisettings.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/playback/device_state.h"
#include "src/system/streaming/subsonic.h"
#include "src/system/device/system.h"
#include "src/system/net/wifi.h"

lv_obj_t *subsonic_screen;

static lv_obj_t *settings_screen;
static lv_obj_t *list_screen;
static lv_obj_t *search_screen;

static gui_config_t *g_cfg;

static lv_obj_t *home_container;
static lv_obj_t *list_container;
static lv_obj_t *list_title;
static lv_obj_t *list_empty;
static lv_obj_t *busy_layer;

/* settings */
static lv_obj_t *server_field;
static lv_obj_t *user_field;
static lv_obj_t *password_field;
static lv_obj_t *remember_value;
static keyboard_t *settings_keyboard;
static lv_obj_t *active_field;
static lv_obj_t *remember_row;

/* search */
static lv_obj_t *search_field;
static keyboard_t *search_keyboard;

typedef enum {
	JOB_NONE = 0,
	JOB_PING,
	JOB_ARTISTS,
	JOB_ARTIST_ALBUMS,
	JOB_ALBUM_SONGS,
	JOB_ALBUM_LIST,
	JOB_SEARCH,
	JOB_PLAY
} job_kind_t;

typedef struct {
	job_kind_t kind;
	char id[SUBSONIC_ID_MAX];
	char query[256];
	char title[160];
	int index;
} job_t;

static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cond = PTHREAD_COND_INITIALIZER;
static bool job_pending;
static bool worker_started;
static job_t pending_job;
static unsigned job_serial;

static subsonic_artist_t artists[200];
static subsonic_album_t albums[200];
static subsonic_song_t songs[200];
static int artist_count;
static int album_count;
static int song_count;
static char result_error[256];
static char result_title[160];
static job_kind_t result_kind;
static char play_path[512];
static char play_title[160];

static job_kind_t list_kind;
static bool list_from_artist;

static void rebuild_home(void);
static void submit_job(const job_t *job);
static void row_clicked_cb(lv_event_t *e);
static void show_list_screen_async(void *user);
static void show_toast_error_async(void *user);
static void play_started_async(void *user);

static bool wifi_is_connected(void) {
#ifdef HOST_BUILD
	return true;
#else
	wifi_status_t status;
	wifi_get_status(&status);
	return status.state == WIFI_STATE_CONNECTED && status.ip[0] != '\0';
#endif
}

static void busy_show(void) { if (busy_layer) { lv_obj_set_hidden(busy_layer, false); lv_obj_move_foreground(busy_layer); } }
static void busy_hide(void) { if (busy_layer) lv_obj_set_hidden(busy_layer, true); }

static void post_error(const char *msg) {
	char *dup = strdup((msg && msg[0]) ? msg : tr("subsonic_request_failed"));
	if (dup) gui_post(show_toast_error_async, dup);
}

static void show_toast_error_async(void *user) {
	char *msg = (char *)user;
	busy_hide();
	if (msg && msg[0]) toast_error(msg);
	free(msg);
}

static void ping_ok_async(void *user) {
	(void)user;
	busy_hide();
	toast_success("subsonic_connected");
}

static void play_started_async(void *user) {
	char *path = (char *)user;
	busy_hide();
	if (!path || !path[0]) { free(path); return; }
	static char path_buf[512];
	static const char *path_ptr[1];
	snprintf(path_buf, sizeof(path_buf), "%s", path);
	free(path);
	path_ptr[0] = path_buf;
	device_state_play_list(path_ptr, 1, 0);
	player_refresh_now_playing();
	player_sheet_open(true);
}

static void *worker_main(void *arg) {
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&job_lock);
		while (!job_pending) pthread_cond_wait(&job_cond, &job_lock);
		job_t job = pending_job;
		job_pending = false;
		unsigned serial = job_serial;
		pthread_mutex_unlock(&job_lock);

		result_error[0] = '\0';
		result_title[0] = '\0';
		result_kind = job.kind;
		if (job.kind != JOB_PLAY && job.kind != JOB_PING) {
			artist_count = album_count = song_count = 0;
		}
		play_path[0] = '\0';
		play_title[0] = '\0';

		bool ok = false;
		switch (job.kind) {
		case JOB_PING:
			ok = subsonic_ping();
			if (!ok) snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		case JOB_ARTISTS: {
			int n = subsonic_get_artists(artists, (int)(sizeof(artists) / sizeof(artists[0])));
			if (n >= 0) { artist_count = n; ok = true; snprintf(result_title, sizeof(result_title), "%s", tr("artists")); }
			else snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		}
		case JOB_ARTIST_ALBUMS: {
			int n = subsonic_get_artist_albums(job.id, albums, (int)(sizeof(albums) / sizeof(albums[0])));
			if (n >= 0) { album_count = n; ok = true; snprintf(result_title, sizeof(result_title), "%s", job.title[0] ? job.title : tr("albums")); }
			else snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		}
		case JOB_ALBUM_SONGS: {
			int n = subsonic_get_album_songs(job.id, songs, (int)(sizeof(songs) / sizeof(songs[0])));
			if (n >= 0) { song_count = n; ok = true; snprintf(result_title, sizeof(result_title), "%s", job.title[0] ? job.title : tr("songs")); }
			else snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		}
		case JOB_ALBUM_LIST: {
			int n = subsonic_get_album_list(albums, (int)(sizeof(albums) / sizeof(albums[0])));
			if (n >= 0) { album_count = n; ok = true; snprintf(result_title, sizeof(result_title), "%s", tr("albums")); }
			else snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		}
		case JOB_SEARCH: {
			int ns=0, na=0, nar=0;
			int n = subsonic_search(job.query, songs, 100, albums, 0, artists, 0, &ns, &na, &nar);
			if (n >= 0) { song_count = ns; ok = true; snprintf(result_title, sizeof(result_title), "%s", job.query); }
			else snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error());
			break;
		}
		case JOB_PLAY: {
			if (job.index < 0 || job.index >= song_count) { snprintf(result_error, sizeof(result_error), "%s", tr("subsonic_request_failed")); break; }
			const subsonic_song_t *song = &songs[job.index];
			char url[SUBSONIC_URL_MAX];
			if (!subsonic_stream_url(song->id, url, sizeof(url))) { snprintf(result_error, sizeof(result_error), "%s", subsonic_last_error()); break; }
			subsonic_cache_set_root(g_cfg ? g_cfg->sd_root_path : storage_sd_root());
			if (!subsonic_cache_start(song->id, url, song->suffix, song->duration, play_path, sizeof(play_path))) {
				const char *ce = subsonic_cache_last_error();
				snprintf(result_error, sizeof(result_error), "%s", (ce && ce[0]) ? ce : tr("download_failed"));
				break;
			}
			snprintf(play_title, sizeof(play_title), "%s", song->title[0] ? song->title : "Subsonic");
			ok = true;
			break;
		}
		default:
			break;
		}

		pthread_mutex_lock(&job_lock);
		bool stale = (serial != job_serial);
		pthread_mutex_unlock(&job_lock);
		if (stale) continue;

		if (!ok) {
			post_error(result_error[0] ? result_error : tr("subsonic_request_failed"));
			continue;
		}

		if (job.kind == JOB_PING) {
			gui_post(ping_ok_async, NULL);
		} else if (job.kind == JOB_PLAY) {
			char *p = strdup(play_path);
			if (p) gui_post(play_started_async, p);
			else post_error(tr("download_failed"));
		} else {
			list_kind = job.kind;
			list_from_artist = (job.kind == JOB_ARTIST_ALBUMS);
			gui_post(show_list_screen_async, NULL);
		}
	}
	return NULL;
}

static void ensure_worker(void) {
	if (worker_started) return;
	worker_started = true;
	pthread_t t;
	if (pthread_create(&t, NULL, worker_main, NULL) == 0) pthread_detach(t);
	else worker_started = false;
}

static void submit_job(const job_t *job) {
	ensure_worker();
	pthread_mutex_lock(&job_lock);
	pending_job = *job;
	job_pending = true;
	job_serial++;
	pthread_mutex_unlock(&job_lock);
	pthread_cond_signal(&job_cond);
	busy_show();
}

static void row_clicked_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) return;
	int index = (int)(intptr_t)lv_event_get_user_data(e);

	if (list_kind == JOB_ARTISTS) {
		if (index < 0 || index >= artist_count) return;
		job_t job = {0};
		job.kind = JOB_ARTIST_ALBUMS;
		snprintf(job.id, sizeof(job.id), "%s", artists[index].id);
		snprintf(job.title, sizeof(job.title), "%s", artists[index].name);
		submit_job(&job);
		return;
	}
	if (list_kind == JOB_ARTIST_ALBUMS || list_kind == JOB_ALBUM_LIST) {
		if (index < 0 || index >= album_count) return;
		job_t job = {0};
		job.kind = JOB_ALBUM_SONGS;
		snprintf(job.id, sizeof(job.id), "%s", albums[index].id);
		snprintf(job.title, sizeof(job.title), "%s", albums[index].name);
		submit_job(&job);
		return;
	}
	/* songs */
	if (index < 0 || index >= song_count) return;
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0};
	job.kind = JOB_PLAY;
	job.index = index;
	submit_job(&job);
}

static void show_list_screen_async(void *user) {
	(void)user;
	busy_hide();
	lv_obj_clean(list_container);
	lv_label_set_text(list_title, result_title[0] ? result_title : tr("subsonic"));

	int count = 0;
	if (result_kind == JOB_ARTISTS) count = artist_count;
	else if (result_kind == JOB_ARTIST_ALBUMS || result_kind == JOB_ALBUM_LIST) count = album_count;
	else count = song_count;

	if (count <= 0) lv_obj_set_hidden(list_empty, false);
	else lv_obj_set_hidden(list_empty, true);

	for (int i = 0; i < count; i++) {
		const char *name = NULL;
		char detail_buf[160];
		detail_buf[0] = '\0';
		if (result_kind == JOB_ARTISTS) {
			name = artists[i].name;
			if (artists[i].album_count > 0) snprintf(detail_buf, sizeof(detail_buf), "%d %s", artists[i].album_count, tr("albums"));
		} else if (result_kind == JOB_ARTIST_ALBUMS || result_kind == JOB_ALBUM_LIST) {
			name = albums[i].name;
			if (albums[i].artist[0]) snprintf(detail_buf, sizeof(detail_buf), "%s", albums[i].artist);
			else if (albums[i].year > 0) snprintf(detail_buf, sizeof(detail_buf), "%d", albums[i].year);
		} else {
			name = songs[i].title;
			if (songs[i].artist[0] && songs[i].album[0]) snprintf(detail_buf, sizeof(detail_buf), "%s - %s", songs[i].artist, songs[i].album);
			else if (songs[i].artist[0]) snprintf(detail_buf, sizeof(detail_buf), "%s", songs[i].artist);
			else if (songs[i].album[0]) snprintf(detail_buf, sizeof(detail_buf), "%s", songs[i].album);
		}
		if (!name || !name[0]) name = "?";

		lv_obj_t *btn = lv_btn_create(list_container);
		lv_obj_set_width(btn, lv_pct(100));
		lv_obj_set_height(btn, detail_buf[0] ? 86 : 72);
		lv_obj_add_style(btn, &theme_style_card, 0);
		lv_obj_set_style_radius(btn, 12, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		lv_obj_set_style_pad_hor(btn, 16, 0);
		lv_obj_set_style_pad_ver(btn, 10, 0);
		lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_scrollbar_mode(btn, LV_SCROLLBAR_MODE_OFF);
		lv_obj_add_event_cb(btn, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		lv_obj_t *lbl = lv_label_create(btn);
		lv_label_set_text(lbl, name);
		lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
		lv_obj_set_width(lbl, lv_pct(100));
		lv_obj_add_style(lbl, &theme_style_text, 0);
		lv_obj_set_style_text_font(lbl, &font_ui_24, 0);
		if (detail_buf[0]) {
			lv_obj_t *dl = lv_label_create(btn);
			lv_label_set_text(dl, detail_buf);
			lv_label_set_long_mode(dl, LV_LABEL_LONG_DOT);
			lv_obj_set_width(dl, lv_pct(100));
			lv_obj_add_style(dl, &theme_style_text_dim, 0);
			lv_obj_set_style_text_font(dl, &font_ui_18, 0);
		}
	}

	switch_screen(list_screen);
}

static void build_busy_layer(void) {
	busy_layer = lv_obj_create(lv_layer_sys());
	lv_obj_set_size(busy_layer, lv_pct(100), lv_pct(100));
	lv_obj_set_pos(busy_layer, 0, 0);
	lv_obj_set_style_bg_color(busy_layer, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(busy_layer, LV_OPA_50, 0);
	lv_obj_set_style_border_width(busy_layer, 0, 0);
	lv_obj_set_style_radius(busy_layer, 0, 0);
	lv_obj_set_scrollbar_mode(busy_layer, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_hidden(busy_layer, true);
	lv_obj_set_flex_flow(busy_layer, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(busy_layer, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_t *spin = spinner_create(busy_layer, &icon_loader_big);
	lv_obj_set_style_image_recolor(spin, lv_color_white(), 0);
	lv_obj_set_style_image_recolor_opa(spin, LV_OPA_COVER, 0);
}

/* ---------- settings screen ---------- */

static void remember_refresh(void) {
	if (!remember_value) return;
	lv_label_set_text(remember_value, subsonic_remember() ? "On" : "Off");
}

static void apply_settings_fields(void) {
	const char *server = lv_textarea_get_text(server_field);
	const char *user = lv_textarea_get_text(user_field);
	const char *pass = lv_textarea_get_text(password_field);
	subsonic_set_credentials(server ? server : "", user ? user : "", pass ? pass : "", subsonic_remember());
}

static void settings_save_cb(lv_event_t *e) {
	(void)e;
	apply_settings_fields();
	toast_success("subsonic_saved");
	rebuild_home();
}

static void settings_test_cb(lv_event_t *e) {
	(void)e;
	apply_settings_fields();
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0}; job.kind = JOB_PING; submit_job(&job);
}

static void remember_toggle_cb(lv_event_t *e) {
	(void)e;
	apply_settings_fields();
	subsonic_set_credentials(subsonic_server(), subsonic_username(), subsonic_password(), !subsonic_remember());
	remember_refresh();
}

static void field_focus_cb(lv_event_t *e) {
	active_field = lv_event_get_target(e);
	keyboard_show_caret(server_field, active_field == server_field);
	keyboard_show_caret(user_field, active_field == user_field);
	keyboard_show_caret(password_field, active_field == password_field);
	if (settings_keyboard) {
		keyboard_set_field(settings_keyboard, active_field);
		keyboard_set_visible(settings_keyboard, true);
	}
}

static void settings_back_cb(lv_event_t *e) {
	(void)e;
	apply_settings_fields();
	rebuild_home();
}

static void settings_accept_cb(lv_event_t *e) {
	(void)e;
	apply_settings_fields();
	keyboard_set_visible(settings_keyboard, false);
	keyboard_show_caret(server_field, false);
	keyboard_show_caret(user_field, false);
	keyboard_show_caret(password_field, false);
	lv_obj_remove_state(server_field, LV_STATE_FOCUSED);
	lv_obj_remove_state(user_field, LV_STATE_FOCUSED);
	lv_obj_remove_state(password_field, LV_STATE_FOCUSED);
}

static lv_obj_t *make_text_field(lv_obj_t *parent, const char *placeholder, bool password) {
	lv_obj_t *ta = lv_textarea_create(parent);
	lv_textarea_set_one_line(ta, true);
	lv_textarea_set_placeholder_text(ta, tr(placeholder));
	lv_obj_set_width(ta, lv_pct(100));
	lv_obj_set_height(ta, 62);
	lv_obj_set_scrollbar_mode(ta, LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_style(ta, &theme_style_card, 0);
	lv_obj_set_style_radius(ta, 12, 0);
	lv_obj_set_style_border_width(ta, 0, 0);
	lv_obj_set_style_shadow_width(ta, 0, 0);
	lv_obj_set_style_pad_all(ta, 14, 0);
	lv_obj_set_style_text_font(ta, &font_ui_24, 0);
	keyboard_style_caret(ta);
	if (password) {
		lv_textarea_set_password_mode(ta, true);
		keyboard_style_password(ta, 0);
	}
	lv_obj_add_event_cb(ta, field_focus_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(ta, field_focus_cb, LV_EVENT_FOCUSED, NULL);
	keyboard_show_caret(ta, false);
	return ta;
}

static void build_settings_screen(gui_config_t *cfg) {
	settings_screen = lv_obj_create(NULL);
	lv_obj_t *container = settingsrow_page(settings_screen, cfg, "subsonic_settings");

	server_field = make_text_field(container, "subsonic_server_url", false);
	user_field = make_text_field(container, "subsonic_username", false);
	password_field = make_text_field(container, "subsonic_password", true);

	remember_row = settingsrow_add(container, "subsonic_remember", &remember_value, remember_toggle_cb, NULL);
	remember_refresh();

	lv_obj_t *save = settingsrow_action(container, "subsonic_save", settings_save_cb, NULL);
	{
		uint32_t n = lv_obj_get_child_count(save);
		for (uint32_t i = 0; i < n; i++) {
			lv_obj_t *ch = lv_obj_get_child(save, (int32_t)i);
			if (lv_obj_check_type(ch, &lv_image_class)) lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
		}
	}

	lv_obj_t *test = settingsrow_action(container, "subsonic_test_connection", settings_test_cb, NULL);
	{
		uint32_t n = lv_obj_get_child_count(test);
		for (uint32_t i = 0; i < n; i++) {
			lv_obj_t *ch = lv_obj_get_child(test, (int32_t)i);
			if (lv_obj_check_type(ch, &lv_image_class)) lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
		}
	}

	/* populate from saved config */
	lv_textarea_set_text(server_field, subsonic_server());
	lv_textarea_set_text(user_field, subsonic_username());
	lv_textarea_set_text(password_field, subsonic_password());

	settings_keyboard = keyboard_create(settings_screen, cfg->screen_width, 316, server_field, NULL, "ok", settings_accept_cb, NULL);
	keyboard_set_visible(settings_keyboard, false);
	keyboard_show_caret(server_field, false);
	keyboard_show_caret(user_field, false);
	keyboard_show_caret(password_field, false);
	/* settingsrow_page() already attached back gesture and styled the screen. */
}

/* ---------- search screen ---------- */

static void run_search(void) {
	const char *q = lv_textarea_get_text(search_field);
	if (!q || !q[0]) return;
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0};
	job.kind = JOB_SEARCH;
	snprintf(job.query, sizeof(job.query), "%s", q);
	submit_job(&job);
}

static void search_accept_cb(lv_event_t *e) { (void)e; run_search(); }

static void search_loaded_cb(lv_event_t *e) {
	(void)e;
	keyboard_reset(search_keyboard);
	keyboard_set_visible(search_keyboard, true);
	lv_obj_add_state(search_field, LV_STATE_FOCUSED);
}

static void build_search_screen(gui_config_t *cfg) {
	search_screen = lv_obj_create(NULL);
	lv_obj_add_style(search_screen, &theme_style_screen, 0);
	settingsrow_title(search_screen, cfg, "subsonic_search");
	int top = settingsrow_content_top(cfg);
	search_field = lv_textarea_create(search_screen);
	lv_textarea_set_one_line(search_field, true);
	lv_textarea_set_placeholder_text(search_field, tr("subsonic_search"));
	lv_obj_set_size(search_field, cfg->screen_width - 2 * cfg->padding, 62);
	lv_obj_set_scrollbar_mode(search_field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(search_field, LV_ALIGN_TOP_LEFT, cfg->padding, top);
	lv_obj_add_style(search_field, &theme_style_card, 0);
	lv_obj_set_style_radius(search_field, 12, 0);
	lv_obj_set_style_border_width(search_field, 0, 0);
	lv_obj_set_style_shadow_width(search_field, 0, 0);
	lv_obj_set_style_pad_all(search_field, 14, 0);
	lv_obj_set_style_text_font(search_field, &font_ui_24, 0);
	keyboard_style_caret(search_field);
	search_keyboard = keyboard_create(search_screen, cfg->screen_width, 316, search_field, &icon_search, NULL, search_accept_cb, NULL);
	lv_obj_add_event_cb(search_screen, search_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	switcher_attach_back_gesture(search_screen);
}

static void build_list_screen(gui_config_t *cfg) {
	list_screen = lv_obj_create(NULL);
	lv_obj_add_style(list_screen, &theme_style_screen, 0);
	list_container = settingsrow_page(list_screen, cfg, "subsonic");
	list_title = settingsrow_page_title(list_screen);
	list_empty = lv_label_create(list_screen);
	lv_label_set_text(list_empty, tr("no_results"));
	lv_obj_add_style(list_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(list_empty, &font_ui_24, 0);
	lv_obj_set_style_text_align(list_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(list_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(list_empty, true);
	switcher_attach_back_gesture(list_screen);
	player_sheet_attach_drag(list_screen, true);
	player_sheet_attach_drag(list_container, true);
}

/* ---------- home ---------- */

static void open_settings_cb(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(server_field, subsonic_server());
	lv_textarea_set_text(user_field, subsonic_username());
	lv_textarea_set_text(password_field, subsonic_password());
	remember_refresh();
	active_field = server_field;
	keyboard_set_field(settings_keyboard, server_field);
	keyboard_reset(settings_keyboard);
	keyboard_set_visible(settings_keyboard, false);
	keyboard_show_caret(server_field, false);
	keyboard_show_caret(user_field, false);
	keyboard_show_caret(password_field, false);
	switch_screen(settings_screen);
}

static void home_artists_cb(lv_event_t *e) {
	(void)e;
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0}; job.kind = JOB_ARTISTS; submit_job(&job);
}

static void home_albums_cb(lv_event_t *e) {
	(void)e;
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0}; job.kind = JOB_ALBUM_LIST; submit_job(&job);
}

static void home_search_cb(lv_event_t *e) {
	(void)e;
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	lv_textarea_set_text(search_field, "");
	switch_screen(search_screen);
}

static void home_test_cb(lv_event_t *e) {
	(void)e;
	if (!subsonic_configured()) { toast_error("subsonic_not_configured"); return; }
	if (!wifi_is_connected()) { toast_error("enable_wi_fi_first"); return; }
	job_t job = {0}; job.kind = JOB_PING; submit_job(&job);
}

static void open_wifi_settings_cb(lv_event_t *e) {
	(void)e;
	if (wifisettings_screen) switch_screen(wifisettings_screen);
}

static void rebuild_home(void) {
	if (!home_container) return;
	lv_obj_clean(home_container);

	if (!wifi_is_connected()) {
		lv_obj_t *note = lv_label_create(home_container);
		lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(note, lv_pct(100));
		lv_obj_add_style(note, &theme_style_text, 0);
		lv_obj_set_style_text_font(note, &font_ui_22, 0);
		lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_text(note, tr("enable_wi_fi_first"));
		lv_obj_t *row = settingsrow_add(home_container, "wi_fi_settings", NULL, open_wifi_settings_cb, NULL);
		lv_obj_set_style_margin_top(row, 16, 0);
	}

	settingsrow_add(home_container, "subsonic_settings", NULL, open_settings_cb, NULL);
	settingsrow_add(home_container, "subsonic_test_connection", NULL, home_test_cb, NULL);
	settingsrow_add(home_container, "artists", NULL, home_artists_cb, NULL);
	settingsrow_add(home_container, "albums", NULL, home_albums_cb, NULL);
	settingsrow_add(home_container, "subsonic_search", NULL, home_search_cb, NULL);

	if (!subsonic_configured()) {
		lv_obj_t *note = lv_label_create(home_container);
		lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(note, lv_pct(100));
		lv_obj_add_style(note, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(note, &font_ui_20, 0);
		lv_obj_set_style_pad_top(note, 10, 0);
		lv_label_set_text(note, tr("subsonic_not_configured_hint"));
	}
}

static void home_loaded_cb(lv_event_t *e) {
	(void)e;
	subsonic_cache_set_root(g_cfg ? g_cfg->sd_root_path : storage_sd_root());
	rebuild_home();
}

void subsonicpage_init(gui_config_t *cfg) {
	g_cfg = cfg;
	subsonic_init();
	subsonic_cache_set_root(g_cfg ? g_cfg->sd_root_path : storage_sd_root());

	subsonic_screen = lv_obj_create(NULL);
	home_container = settingsrow_page(subsonic_screen, cfg, "subsonic");

	build_settings_screen(cfg);
	build_list_screen(cfg);
	build_search_screen(cfg);
	build_busy_layer();

	lv_obj_add_event_cb(subsonic_screen, home_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	switcher_attach_back_gesture(subsonic_screen);
	player_sheet_attach_drag(subsonic_screen, true);
	player_sheet_attach_drag(home_container, true);

	rebuild_home();
}
