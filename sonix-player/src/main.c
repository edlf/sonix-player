#include "lvgl/lvgl.h"

#include <dirent.h>
#include <malloc.h>
#include <poll.h>
#include <sys/mman.h>
#include <pthread.h>
#include <linux/input.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/gui/nowplaying/cover.h"
#include "src/system/audio/waveform.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/powermenu.h"
#include "src/gui/shell/cardrepair.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/settings/powersettings.h"
#include "src/gui/settings/settings.h"
#include "src/system/device/adb.h"
#include "src/system/audio/alsa-controls.h"
#include "src/system/playback/sleeptimer.h"
#include "src/system/audio/usbaudio.h"
#include "src/system/audio/audio.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/bluetooth/btlog.h"
#include "src/system/bluetooth/btplayer.h"
#include "src/system/device/clock.h"
#include "src/system/device/display.h"
#include "src/system/device/chargescreen.h"
#include "src/system/device/factoryreset.h"
#include "src/system/core/config.h"
#include "src/system/core/guard.h"
#include "src/system/core/lang.h"
#include "src/system/device/led.h"
#include "src/system/audio/eq.h"
#include "src/system/audio/headset.h"
#include "src/system/input/keymap.h"
#include "src/system/streaming/qobuz.h"
#include "src/system/streaming/tidal.h"
#include "src/system/remote/dlna.h"
#include "src/system/gearboy/gbdb.h"
#include "src/system/gearboy/gearboy.h"
#include "src/system/remote/sonixlink.h"
#include "src/system/core/panel.h"
#include "src/system/streaming/qobuzcache.h"
#include "src/system/streaming/podcastcache.h"
#include "src/system/streaming/podcastsubs.h"
#include "src/system/streaming/podcaststate.h"
#include "src/system/streaming/tidalcache.h"
#include "src/system/streaming/streamkeys.h"
#include "src/system/lastfm/lastfm.h"
#include "src/system/listenbrainz/listenbrainz.h"
#include "src/system/library/library.h"
#include "src/system/library/playcount.h"
#include "src/system/core/logging.h"
#include "src/system/playback/playlist.h"
#include "src/system/library/playlists.h"
#include "src/system/device/power.h"
#include "src/system/streaming/radio.h"
#include "src/system/device/screenshot.h"
#include "src/system/device/sysinfo.h"
#include "src/system/net/tls.h"
#include "src/system/device/system.h"
#include "src/system/device/usb.h"
#include "src/system/core/utils.h"
#include "src/system/net/wifi.h"


static volatile sig_atomic_t running = 1;

#ifdef HOST_BUILD
// Screenshot trigger on the simulator. The device uses volume-up plus power,
// physical keys that do not exist here, so creating /tmp/sonix/shot takes their
// place and runs the same screenshot path (copy, flash, PNG writer).
static void host_shot_poll_cb(lv_timer_t *timer) {
	(void)timer;
	if (access("/tmp/sonix/shot", F_OK) == 0) {
		remove("/tmp/sonix/shot");
		screenshot_request();
	}
}
#else
// Screenshot over adb (adb_screenshot.sh in sonix-tree). The framebuffer
// cannot simply be read from outside: the Ingenic driver lets read() reach the
// first page only, and the player shows the second half of the time. So the
// script asks: it creates /tmp/sonix/adbshot, and the frame on screen is
// written to /tmp/sonix/adbshot.png for it to pull.
static void adb_shot_poll_cb(lv_timer_t *timer) {
	(void)timer;
	if (access("/tmp/sonix/adbshot", F_OK) == 0) {
		remove("/tmp/sonix/adbshot");
		screenshot_request_to("/tmp/sonix/adbshot.png");
	}
}
#endif

// "Remember track", deferred: restoring the remembered track kicks off a cover
// decode and an audio open, which must not run while the very first frame is
// still being put together. It is scheduled a moment after the UI has painted.
// True when a track was put back.
static bool restore_saved_track(void) {
	char saved_track[512];
	double saved_pos = 0;
	if (!library_playback_state_load(saved_track, sizeof(saved_track), &saved_pos) ||
		access(saved_track, R_OK) != 0) {
		return false;
	}

	// The queue is saved next to the track, so a library list or a shuffled
	// order comes back as the queue the user left behind rather than as a
	// folder queue built out of the remembered file.
	// A queue that was a library list comes back as the query it was, re-run
	// against whatever the library holds now, so a rescan since the last boot
	// is reflected rather than restored around.
	library_index_spec_t spec;
	int spec_pos = 0;
	bool had_query = library_queue_load_query(&spec, &spec_pos);
	if (had_query) {
		library_index_t *ix = library_index_open(spec.kind, spec.filter, spec.value, spec.order, spec.desc);
		if (library_index_count(ix) > 0) {
			// Whatever was added to that queue by hand rides in the same table
			// the path form uses; here it is a handful of rows, not a library.
			// Each carries the slot it sat at, so they go back where they were
			// instead of in front of whatever is playing.
			char **extra = NULL;
			int *extra_slots = NULL;
			int extra_count = library_queue_load_extra(&extra, &extra_slots);
			player_restore_index(ix, spec_pos, (const char *const *)extra, extra_slots, extra_count, saved_track,
								 saved_pos);
			library_queue_free(extra, extra_count);
			free(extra_slots);
			return true;
		}
		library_index_close(ix);
	}

	// The rows form, but only when there was no query: with one, whatever is in
	// that table is the handful of tracks added to the library queue by hand,
	// and restoring those alone comes back as a two-track folder queue.
	char **queue = NULL;
	int queue_index = 0;
	bool queue_custom = false;
	int queue_count = had_query ? 0 : library_queue_load(&queue, &queue_index, &queue_custom);
	if (queue_count > 0) {
		player_restore_list((const char *const *)queue, queue_count, queue_index, queue_custom, saved_track, saved_pos);
		library_queue_free(queue, queue_count);
		return true;
	}

	player_restore_track(saved_track, saved_pos);
	return true;
}

static void restore_track_timer_cb(lv_timer_t *timer) {
	lv_timer_delete(timer);
	restore_saved_track();
}

#ifndef HOST_BUILD
// Powering the Bluetooth radio down waits for three daemons to take their
// SIGTERM, so it happens off the interface thread. See the call site.
static void *bluetooth_off_thread(void *arg) {
	(void)arg;
	power_bluetooth_off();
	return NULL;
}
#endif

static void sigint_handler(int sig) {
	(void)sig;
	running = 0;
}


#ifndef HOST_BUILD
// Called instead of returning from main() when something has gone wrong.
static void park(const char *reason) {
	fprintf(stderr, "*** %s\n", reason);
	fprintf(stderr, "*** staying alive so the device does not reboot; kill it over ADB to exit\n");
	fflush(stderr);

	while (running) {
		sleep(3600);
	}
}
#endif


#ifdef HOST_BUILD
#include <SDL2/SDL.h>

#define GET_MUSIC_DIR() (snprintf((char[256]){0}, 256, "%s/Music", getenv("HOME") ? getenv("HOME") : ""))
#else
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif

// The longest the main loop will ever sleep between passes of
// lv_timer_handler(). See the loop itself for why this cap exists.
#define MAIN_LOOP_MAX_SLEEP_MS 250


static uint32_t custom_tick_get(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (ts.tv_sec * 1000) + (ts.tv_nsec / 1000000);
}

// The card being checked: see storage_set_check_callback().
//
// At boot the check runs on this thread before gui_init(), with nothing on the
// panel but the boot logo, for as long as fsck takes. A plain screen of text
// is drawn straight onto the active screen and pushed out with lv_refr_now(),
// since no timer is running yet to draw it; gui_init() builds its own screens
// over it afterwards. A card put in later is checked on a card thread, with the
// interface up: the modal says it there, through gui_post().
static pthread_t main_thread;
static lv_obj_t *card_check_notice;

static void card_check_modal(void *user) {
	if (user) {
		gui_modal_show(NULL, lv_color_black(), "sd_card_repairing", "sd_card_repairing_note");
	} else {
		gui_modal_hide();
	}
}

static void card_check_notify(bool checking) {
	if (!pthread_equal(pthread_self(), main_thread)) {
		gui_post(card_check_modal, checking ? (void *)1 : NULL);
		return;
	}

	if (!checking) {
		if (card_check_notice) {
			lv_obj_delete(card_check_notice);
			card_check_notice = NULL;
		}
		return;
	}
	if (card_check_notice) {
		return;
	}

	card_check_notice = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(card_check_notice);
	lv_obj_set_size(card_check_notice, LV_PCT(100), LV_PCT(100));
	lv_obj_set_style_bg_color(card_check_notice, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(card_check_notice, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(card_check_notice, 30, 0);
	lv_obj_set_flex_flow(card_check_notice, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(card_check_notice, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(card_check_notice, 16, 0);

	lv_obj_t *title = lv_label_create(card_check_notice);
	lv_obj_set_width(title, LV_PCT(100));
	lv_obj_set_style_text_font(title, &font_ui_24_bold, 0);
	lv_obj_set_style_text_color(title, lv_color_white(), 0);
	lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(title, tr("sd_card_repairing"));

	lv_obj_t *note = lv_label_create(card_check_notice);
	lv_obj_set_width(note, LV_PCT(100));
	lv_obj_set_style_text_font(note, &font_ui_20, 0);
	lv_obj_set_style_text_color(note, lv_color_make(0xb0, 0xb0, 0xb0), 0);
	lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(note, tr("sd_card_repairing_note"));

	lv_refr_now(NULL);
}

// Whether to repair a card left dirty: see storage_set_repair_prompt(). Asked
// the way the check is shown: drawn and answered here at boot, through the
// interface from a card thread.
static bool card_repair_prompt(storage_repair_question_t question) {
	if (pthread_equal(pthread_self(), main_thread)) {
		return cardrepair_ask_here(question);
	}
	return cardrepair_ask_posted(question);
}

static void post_gui_popup(const char *message, void *user_data) {
	(void)user_data;
	gui_notify_popup(message);
}

#ifdef HOST_BUILD
// The folder that stands in for the memory card: SONIX_SD_ROOT, else the
// documents folder named by XDG, else ~/Documents or ~/Documenti.
static void host_card_root(char *out, size_t size) {
	const char *forced = getenv("SONIX_SD_ROOT");
	if (forced && forced[0]) {
		snprintf(out, size, "%s", forced);
		return;
	}

	const char *home = getenv("HOME");
	if (!home || !home[0]) {
		home = ".";
	}

	char conf[1024];
	snprintf(conf, sizeof(conf), "%s/.config/user-dirs.dirs", home);
	FILE *f = fopen(conf, "r");
	if (f) {
		char line[1024];
		while (fgets(line, sizeof(line), f)) {
			const char *eq = strchr(line, '=');
			if (!eq || strncmp(line, "XDG_DOCUMENTS_DIR", 17) != 0) {
				continue;
			}
			char value[1024];
			snprintf(value, sizeof(value), "%s", eq + 1);
			value[strcspn(value, "\r\n")] = '\0';

			char *v = value;
			size_t len = strlen(v);
			if (len >= 2 && v[0] == '"' && v[len - 1] == '"') {
				v[len - 1] = '\0';
				v++;
			}
			if (strncmp(v, "$HOME", 5) == 0) {
				snprintf(out, size, "%s%s", home, v + 5);
			} else {
				snprintf(out, size, "%s", v);
			}
			fclose(f);
			if (out[0]) {
				return;
			}
			f = NULL;
			break;
		}
		if (f) {
			fclose(f);
		}
	}

	snprintf(out, size, "%s/Documents", home);
	if (access(out, F_OK) == 0) {
		return;
	}
	char documents_italian[1024];
	snprintf(documents_italian, sizeof(documents_italian), "%s/Documenti", home);
	if (access(documents_italian, F_OK) == 0) {
		snprintf(out, size, "%s", documents_italian);
	}
}
#endif

#ifndef HOST_BUILD
// The kernel's real-time throttling: of every sched_rt_period_us, at most
// sched_rt_runtime_us goes to real-time threads and the rest to everything
// else. At -1 there is no limit, and one real-time thread that stops blocking
// holds the single core for good: the interface, the card's I/O and the kernel
// threads never run again, and the device resets with nothing on the card.
// Held to nine tenths of the period, so a spin slows the device down instead.
#define RT_SHARE_TENTHS 9

static long read_proc_long(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) {
		return 0;
	}
	long v = 0;
	if (fscanf(f, "%ld", &v) != 1) {
		v = 0;
	}
	fclose(f);
	return v;
}

static void limit_realtime_share(void) {
	long period = read_proc_long("/proc/sys/kernel/sched_rt_period_us");
	long runtime = read_proc_long("/proc/sys/kernel/sched_rt_runtime_us");
	if (period <= 0) {
		return;
	}
	long wanted = period / 10 * RT_SHARE_TENTHS;
	if (runtime >= 0 && runtime <= wanted) {
		return;
	}
	FILE *f = fopen("/proc/sys/kernel/sched_rt_runtime_us", "w");
	if (f) {
		fprintf(f, "%ld", wanted);
		fclose(f);
	}
}
#endif

int main(void) {
	// On this device dying means rebooting (see above).
	install_signal_guards();

	// How the allocator behaves matters more here than anywhere else. glibc
	// raises its mmap threshold on its own once it sees large blocks being
	// freed, after which a decoded cover comes out of the arena instead of its
	// own mapping -- and the arena never shrinks. Pinning both thresholds
	// keeps every large, short-lived allocation in a mapping that is handed
	// straight back to the kernel when it is freed.
	mallopt(M_MMAP_THRESHOLD, 96 * 1024);
	mallopt(M_TRIM_THRESHOLD, 128 * 1024);
	signal(SIGINT, sigint_handler);

	logging_init();

	printf("Starting sonix_player...\n");

	// After logging_init and not before it: both of these say what they did,
	// and anything printed before the log is holding output goes to whatever
	// the launcher left on stdout, which on this device is nothing.
	//
	// Nothing between here and there maps executable pages, so the set this
	// walks is the same one it would find a few lines earlier.
#ifndef HOST_BUILD
	set_oom_priority("-500");

	lock_code_pages();

	// Before the first real-time thread starts.
	limit_realtime_share();
#endif

#ifndef HOST_BUILD
	// Straight away, before anything is opened: how much RAM the binary takes
	// and how much is left for the rest of the device. Here and not up at
	// lock_code_pages() because nothing collects stderr before logging_init().
	//
	// Printed every time, because the player sets oom_score_adj to -500: when
	// RAM runs out the kernel kills something else, and if that is a system
	// service the device restarts with nothing in the player's log to say so.
	report_memory("startup");
#endif

	// Settings live on the UBIFS partition, the one writable place that is
	// always present: the rootfs is read-only and the card may be missing.
	// SONIX_CONFIG points it somewhere else for the host build and for testing.
	const char *config_file = getenv("SONIX_CONFIG");
#ifndef HOST_BUILD
	if (!config_file) {
		config_file = "/usr/data/device_config.ini";
	}
	struct stat config_st;
	bool first_start = stat(config_file, &config_st) != 0;
#endif
	config_init(config_file);

	// A start by the cable is the charging screen alone, until the power key is
	// held: before anything else opens the display, the keys or the audio.
	chargescreen_run_if_wanted();
	chargescreen_mark(CHARGESCREEN_MARK_STARTED);

#ifndef HOST_BUILD
	// Before the card is mounted and before either radio starts.
	factoryreset_clear_stock_data(first_start);
#endif

	// The reader's own file, beside the settings. SONIX_EBOOK_CONFIG moves it for
	// the host build the same way SONIX_CONFIG moves the other one; with neither
	// set on the host both stay unset and the reader keeps its state in memory
	// for the session.
	const char *ebook_file = getenv("SONIX_EBOOK_CONFIG");
#ifndef HOST_BUILD
	if (!ebook_file) {
		ebook_file = "/usr/data/ebook_config.ini";
	}
#endif
	config_store_init(config_ebook_store(), ebook_file);

	// A player updated in place has its reading positions in the main settings
	// file. They are moved once, here, and both files are written: leaving them
	// behind would reset every book on the shelf to its first page.
	if (config_store_move_section(config_main_store(), config_ebook_store(), "ebook") > 0) {
		config_store_save(config_ebook_store());
		config_save();
	}

	// The interface's own text, before any of it is built. SONIX_LANG_DIR points
	// it somewhere else for the host build, the same way SONIX_CONFIG does.
	const char *lang_dir = getenv("SONIX_LANG_DIR");
	lang_init(lang_dir && lang_dir[0] ? lang_dir : LANG_DIR);
	// The playback mode (repeat/shuffle) as it was left. Restored before the
	// GUI builds, so the repeat button is born showing the right icon.
	playlist_set_mode((playback_mode_t)config_get_int("player", "playback_mode", 0));
	// The equalizer's bands and switch, before any playback can start.
	eq_init();
	// Gapless playback, before anything can start: the engine reads this at
	// the end of every track.
	audio_set_gapless(config_get_int("audio", "gapless", 0) != 0);
	clock_init();
	adb_apply_saved_state();
	// The buttons on the headset cable: the kernel module starts disabled and
	// only remembers what was last written to it, so the configured state has
	// to be written back on every boot, on or off.
	headset_init();
	// What the three side keys do: the table is read once here, and the key
	// threads consult it on every press.
	keymap_init();

	// Which player this is. Before the display, because on the simulator the
	// window opens at the panel size of the model named in the file; on the
	// device the framebuffer answers that question itself and this is read for
	// the update file's name, the converter's name and the serial number.
	sysinfo_load();

	// The streaming services' application keys, and Qobuz with them. Before
	// the GUI builds its pages, because the Qobuz page is drawn one way or
	// the other depending on whether the keys are there.
	streamkeys_init();
	qobuz_init();
	tidal_init();
	lastfm_init();
	listenbrainz_init();

	lv_init();

	// lv_init() seeds its generator with a literal (0x1234ABCD), so without
	// this the sequence is the same on every boot -- and lv_rand() picks the
	// track a shuffle starts on. The queue's own deal seeds from the clock
	// itself (playlist.c seed_once); only the starting point comes from here.
	//
	// After lv_init(), never before: it would overwrite this.
	lv_rand_set_seed((uint32_t)time(NULL) ^ (uint32_t)getpid());

	// The fonts, before anything can create a widget: every lv_font_t the
	// interface points at is filled in here, from /usr/resource/sonix/fonts through
	// FreeType -- the stock player's own mechanism. Without default.otf there
	// is no drawing so much as an error message, so that is fatal.
	if (!fonts_init()) {
#ifdef HOST_BUILD
		fprintf(stderr, "fonts: no default.otf in usr/resource/sonix/fonts or assets/fonts --\n"
						"       start the simulator from the folder that holds them\n");
		return 1;
#else
		park("fonts: /usr/resource/sonix/fonts/default.otf is missing or unreadable");
		return 1;
#endif
	}

	lv_tick_set_cb(custom_tick_get);

#ifdef HOST_BUILD
	printf("Initializing Host Build (SDL2 simulation)...\n");
	lv_display_t *disp = display_init();
	if (!disp) {
		return 1; // on a PC, exiting is the right thing to do
	}

	char music_path[1024];
	host_card_root(music_path, sizeof(music_path));
	fprintf(stderr, "card: %s\n", music_path);
#else
	printf("Initializing Target Build (Linux Framebuffer and EVDEV touch)...\n");
	lv_display_t *disp = display_init();
	if (!disp) {
		park("no framebuffer: cannot start the UI");
		return 1;
	}
#endif

	// Nothing in the firmware mounts the microSD on its own: mdev has no rule
	// for mmcblk. In HiBy OS the stock hiby_player asked its sys_server daemon
	// to, as the hotplug manager. Sonix runs neither, so the player mounts it
	// itself, which is what manage_mount does; it still stays out of the way
	// if it finds the card already mounted.
	storage_config_t storage_cfg = {
		// Both NULL: the player probes the block devices and the mount-point
		// names the stock firmware uses and reports what it found in the log.
		.device = NULL,
		.mount_point = NULL,
#ifdef HOST_BUILD
		.manage_mount = false, // never touch the developer's own filesystem
#else
		.manage_mount = true,
#endif
	};

#ifdef HOST_BUILD
	// A PC has no battery here, so the status bar would always show an empty
	// shell. Point these at any two files to fake one while working on the UI:
	//   echo 80 > /tmp/cap; echo Charging > /tmp/stat
	//   SONIX_BATTERY_CAPACITY=/tmp/cap SONIX_BATTERY_STATUS=/tmp/stat ./sonix_player_host
	battery_config_t battery_cfg = {
		.battery_capacity_file = getenv("SONIX_BATTERY_CAPACITY"),
		.battery_status_file = getenv("SONIX_BATTERY_STATUS"),
	};
#else
	// Both NULL: the player enumerates /sys/class/power_supply and picks the
	// battery and the chargers out by their `type`, the same way the stock
	// firmware does. Hardcoding "battery" and "mp2731-charger" would work today
	// and break on the next revision.
	battery_config_t battery_cfg = {
		.battery_capacity_file = NULL,
		.battery_status_file = NULL,
	};
#endif

	system_config_t system_cfg = {
		.battery_cfg = &battery_cfg,
		.storage_cfg = &storage_cfg,
	};

	main_thread = pthread_self();
	storage_set_check_callback(card_check_notify);
	storage_set_repair_prompt(card_repair_prompt, cardrepair_cancel);
	system_start_services(&system_cfg, post_gui_popup, NULL);

#ifndef HOST_BUILD
	logging_attach_sd(storage_sd_root());
	btlog_card_attach(storage_sd_root());
	// Now that the log is on the card: whatever the kernel said about the
	// previous run, which is the only place a SIGKILL leaves a trace.
	logging_report_previous_run();
#endif

	// The panel: the model, not the framebuffer. See panel_size().
	int panel_w = 0, panel_h = 0;
#ifndef HOST_BUILD
	int fb_w = (int)lv_display_get_horizontal_resolution(disp);
	int fb_h = (int)lv_display_get_vertical_resolution(disp);
	panel_size(&panel_w, &panel_h, fb_w, fb_h);

	// What the framebuffer says it is, beside what the interface is being laid
	// out at. They should agree; when they do not, this line is the one that
	// says so, and it costs nothing to print once.
	if (fb_w != panel_w || fb_h != panel_h) {
		printf("panel: the framebuffer reports %dx%d, the model says %dx%d -- laying out at the model's\n", fb_w,
			   fb_h, panel_w, panel_h);
	}
#else
	panel_size(&panel_w, &panel_h, 0, 0);
#endif

	{
		const sysinfo_model_t *model = sysinfo_model();
		printf("panel: laying the interface out at %dx%d (%s)\n", panel_w, panel_h,
			   model ? model->name : "no model this build knows, so the default");
	}

	gui_config_t gui_cfg = {
		.screen_width = (uint32_t)panel_w,
		.screen_height = (uint32_t)panel_h,
		.top_bar_height = 44,
		.padding = 15,
#ifdef HOST_BUILD
		.sd_root_path = music_path,
#else
		// Resolved by the mount code above rather than hardcoded: /mnt/sd_0,
		// /data/mnt/sd_0 and /usr/data/mnt/sd_0 are the same directory reached
		// through different symlinks, and which one is real varies by firmware.
		.sd_root_path = storage_sd_root(),
#endif
	};

	// Artwork thumbnails are kept on the card, next to the music, so that
	// browsing a library only ever decodes each cover once -- the same trick
	// the stock player uses with its own .hiby/.../cache folder.
	cover_set_cache_dir(gui_cfg.sd_root_path);

	// The shapes of tracks, for the player's alternative layout. The worker
	// sleeps until a page asks for one, so starting it costs a thread and
	// nothing else.
	waveform_set_cache_dir(gui_cfg.sd_root_path);
	waveform_start();

	// User playlists: plain .m3u files in <card>/Playlist.
	playlists_init(gui_cfg.sd_root_path);

	// And the tree "play by folder" is allowed to walk: the same card, so the
	// walk cannot wander off it.
	playlist_set_card_root(gui_cfg.sd_root_path);

	// MSEB presets: one small file each in <card>/.local/MSEB.
	mseb_presets_set_dir(gui_cfg.sd_root_path);
	eq_presets_set_dir(gui_cfg.sd_root_path);
	peq_presets_set_dir(gui_cfg.sd_root_path);

	// The music index, beside the thumbnails. Same schema as the stock
	// player's, so the two can read each other's database.
	if (gui_cfg.sd_root_path && gui_cfg.sd_root_path[0]) {
		// A card that cannot be written to keeps its databases in /tmp instead.
		// They do not survive a reboot, so the library has to be scanned again
		// each time -- but with no library.db at all, library_scan_start()
		// gives up at its first line and the scan button does nothing, for any
		// database and with no message. The thumbnail cache falls back the
		// same way.
		const char *db_root = gui_cfg.sd_root_path;
		if (!storage_sd_writable()) {
			db_root = "/tmp";
			mkdir("/tmp/.local", 0755);
			fprintf(stderr, "main: the card is read-only, so the databases live in /tmp for this session\n");
		}

		// Before the index opens, because the collation it registers reads it.
		library_set_skip_articles(config_get_int("player", "skip_articles", 1) != 0);

		char db_path[600];
		snprintf(db_path, sizeof(db_path), "%s/.local/library.db", db_root);
		// Not for a card whose repair was refused: its file system may be
		// damaged, so the index is left closed until it is repaired.
		bool databases = storage_card_databases_enabled();
		if (databases) {
			library_open(db_path);
		} else {
			fprintf(stderr, "main: the card was not repaired, so the library and audiobook databases stay closed\n");
		}
		// The same file the app downloads: one index, served as it is.
		sonixlink_set_db_path(db_path);

		// The thumbnails the player has already made for its own lists: the app
		// downloads that same file rather than having a second one built for it.
		char thumbs_path[600];
		snprintf(thumbs_path, sizeof(thumbs_path), "%s/.local/thumbnails", db_root);
		sonixlink_set_thumbs_path(thumbs_path);

		// The audiobook index lives beside it, in its own file.
		snprintf(db_path, sizeof(db_path), "%s/.local/audiobooks.db", db_root);
		if (databases) {
			audiobookdb_open(db_path);
		}

		// And the radio's own: the starred stations and the last few played.
		radio_store_open(db_root);
	}

	// TLS, so an https:// station can be opened at all. Warmed up here rather
	// than on first use for two reasons: the first call parses a ~200 KB
	// certificate bundle, which on this CPU is long enough to be felt if it
	// happens while a list is being drawn, and the log line it prints says
	// which bundle was found -- which is the first thing to look at when
	// https stations fail.
	tls_set_card_root(gui_cfg.sd_root_path);
	// Where downloaded stream tracks go. The real card is used -- the same
	// root the Qobuz page and the card watcher use -- and not
	// gui_cfg.sd_root_path, which on the simulator is a different folder: the
	// cache and the code that cleans it must agree on one root.
	const char *card_root = storage_sd_root();
	qobuzcache_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	tidalcache_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	podcastcache_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	podcastsubs_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	podcaststate_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	// And where a track arriving over DLNA lands: same card, same reason.
	dlna_set_root(card_root && card_root[0] ? card_root : gui_cfg.sd_root_path);
	// And where the emulator looks for Games/GB and Games/GBC. Unlike the
	// lines above this uses gui_cfg.sd_root_path and not storage_sd_root():
	// those write a cache, which belongs on the real card, while games are
	// the user's own files and live where the user's music lives. On the
	// device the two are the same (see how gui_cfg is filled in); on the
	// simulator they are not, which is what makes the page testable without
	// the device.
	gbdb_set_root(gui_cfg.sd_root_path);

	// Rows pointing into the stream caches are dropped once at boot: a cache
	// file may be gone, and starring a streamed track goes to the account
	// rather than to the local database.
	library_forget_under(qobuzcache_dir());
	library_forget_under(tidalcache_dir());
	if (!tls_available()) {
		fprintf(stderr, "tls: unavailable; https radio stations cannot be opened\n");
	}

	// The radios, before the interface: both read their switch out of the
	// config here, and the Wireless pages are built from those switches, so a
	// Wi-Fi left on is drawn as on from the first frame. Each starts a worker
	// and returns at once; if a switch was on, the bring-up happens on that
	// worker while the interface carries on drawing.
	wifi_init();
	// Before the radio, so a bring-up that fails is in the Bluetooth log from
	// its first line.
	btlog_init();
	bluetooth_init();
	// Its worker starts here but stays idle: no socket is opened until the
	// switch is on, which the same config read decides.
	sonixlink_init();

	// The sleep timers, as they were left. Before the interface: the music,
	// audiobook and podcast pages read their switch and their wheels while
	// they are built, and read before this they all say off, 0 minutes.
	sleeptimer_init();

	gui_init(&gui_cfg);

	// Following what is played, for the play counts and the scrobblers. Its
	// own timer, so it runs whichever settings pages are built.
	playcount_init();

	// "Rotate screen", as it was left. After gui_init so there are screens to
	// redraw, and before the first frame the user sees.
	if (config_get_int("screen", "rotate_180", 0)) {
		display_set_rotated(true);
	}

	// The USB-C port, allowed to take a peripheral. Before the volume restore
	// below, so that a DAC already plugged in at boot is found and the level
	// lands on it rather than on a CS43198 nobody is listening to.
	usbaudio_init();
	usbaudio_poll();

	// "Remember volume": the saved levels replace audio_init's default. Every
	// output's, not only the one in use, because which output is in force at
	// boot depends on what is plugged in or connected: loading one level would
	// start another output at the wrong level and then write that level over
	// the right one.
	//
	// The two sockets fall back to the 3.5 mm level and USB-C to whatever the
	// jack was left at: a player updating from a build that kept one level for
	// all of them comes up exactly where it was, and the levels part company
	// from the first time each output is used.
	if (config_get_int("player", "remember_volume", 0)) {
		int wired = (int)config_get_int("player", "volume", get_volume_percent());
		int balanced = (int)config_get_int("player", "volume_balanced", wired);
		int usb = (int)config_get_int("player", "volume_usb", wired);
		int bt = (int)config_get_int("wireless", "bt_volume", wired);
		volume_profile_init(wired, bt);
		volume_profile_set_level(VOLUME_OUTPUT_BALANCED, balanced);
		volume_profile_set_level(VOLUME_OUTPUT_USB, usb);

		// Which one the player is actually on right now. The routing watcher
		// would settle it within a second anyway, but a second of the wrong
		// loudness in a pair of headphones is exactly the second that matters.
		int level = wired;
		if (bluetooth_audio_active()) {
			level = bt;
			volume_profile_set_output(VOLUME_OUTPUT_BLUETOOTH);
		} else if (usbaudio_active()) {
			level = usb;
			volume_profile_set_output(VOLUME_OUTPUT_USB);
		} else if (headphone_jack_state() == JACK_BALANCED) {
			level = balanced;
			volume_profile_set_output(VOLUME_OUTPUT_BALANCED);
		}
		set_volume_percent(level);
	}

	// "Remember track", once the first frames are on screen (see the timer).
	//
	// Except with "Show Now Playing at startup" (Music > Display options): then
	// the first frame is the now-playing page, so the track is put back here,
	// before it, and the page opened over the home screen without the slide.
	// The artwork still arrives from its worker a moment later.
	if (config_get_int("player", "remember_track", 0)) {
		if (config_get_bool("music", "nowplaying_at_boot", false)) {
			if (restore_saved_track()) {
				player_sheet_open(false);
			}
		} else {
			lv_timer_create(restore_track_timer_cb, 600, NULL);
		}
	}


#ifdef HOST_BUILD
	lv_timer_create(host_shot_poll_cb, 200, NULL); // see host_shot_poll_cb
#else
	lv_timer_create(adb_shot_poll_cb, 250, NULL); // see adb_shot_poll_cb
#endif

	// The media player bluez shows to the headphones. After gui_init, because
	// the transport commands it receives are sent onto the GUI thread; it does
	// nothing at all until Bluetooth is switched on.
	btplayer_init();

	// The status LED: aqua from power-on, exactly like the stock firmware.
	led_init();

#ifndef HOST_BUILD
	// USB mass storage: hand the card to a PC when one is attached, exactly
	// like the stock firmware (see usb.h).
	usb_start(storage_sd_device(), storage_sd_root());
#endif

	// power / display idle management (backlight, screen-off, SoC suspend).
	// On the host build every device path is left NULL so nothing touches the
	// developer's own backlight/framebuffer/suspend.
	power_config_t power_cfg = {
#ifdef HOST_BUILD
		.brightness_path = NULL,
		.max_brightness_path = NULL,
		.blank_path = NULL,
#else
		.brightness_path = "/sys/class/backlight/backlight_pwm0/brightness",
		.max_brightness_path = "/sys/class/backlight/backlight_pwm0/max_brightness",
		// Screen on/off via the framebuffer blank node -- the same mechanism
		// Rockbox's HiBy port uses. Writing here powers the backlight, panel,
		// and touch controller together, and is reliably reversible.
		.blank_path = "/sys/class/graphics/fb0/blank",
		// The suspend-to-RAM prototype writes "mem" here. NULL on the host
		// build like every other device path, so nothing touches the
		// developer's own machine.
		.power_state_path = "/sys/power/state",
#endif
		.brightness = -1, // adopt the panel's current level as the on-brightness
		.screen_off_enabled = false,
		// Off unless asked for in Settings. Blanking this panel powers the
		// touch controller down with it, so the screen cannot be woken by
		// touching it -- only by the power key. A timer that traps the user
		// like that is not something to have on by default.
		.screen_off_timeout_ms = 60000,
	};
	// Whatever was chosen in Settings last time.
	power_cfg.screen_off_timeout_ms = (uint32_t)config_get_int("power", "screen_off_seconds", 0) * 1000;
	power_cfg.screen_off_enabled = (power_cfg.screen_off_timeout_ms > 0);
	// The brightness picked in Settings > Screen; -1 (not set yet) keeps
	// the adopt-the-panel's-level behaviour above.
	power_cfg.brightness = config_get_int("screen", "brightness", -1);
	// Double-tap wake as it was left: the touch controller's gesture switch
	// must be told again on every boot.
	power_set_double_tap_wake(config_get_int("screen", "double_tap_wake", 0) != 0);

	power_init(&power_cfg, disp);

	// Charge limit, automatic shutdown and standby, as they were left. The
	// screen timeout is the Screen page's setting and comes from there.
	powersettings_apply();
	settings_apply_screen_off();

#ifndef HOST_BUILD
	// Bluetooth off. A firmware whose /etc/init.d/S80_bt_init has not been
	// replaced powers the radio up at every boot -- rfkill on, patchram,
	// bluetoothd, bluealsa -- and with the switch off nothing in this player
	// talks to it, so it is current spent on nothing. Done on a thread of its
	// own because it waits for the daemons to go, and the interface must not
	// stall for it.
	//
	// Not when Bluetooth is switched on in Wireless: the stack that is already
	// up is the one bluetooth_init() is about to want.
	if (config_get_int("power", "bluetooth_off", 1) && !config_get_int("wireless", "bluetooth", 0)) {
		pthread_t bt_thread;
		if (pthread_create(&bt_thread, NULL, bluetooth_off_thread, NULL) == 0) {
			pthread_detach(bt_thread);
		}
	}
#endif

	// The main event loop: run whatever LVGL timers are due, then sleep until
	// the next one is.
	//
	// The sleep is capped, and that cap is not a nicety. lv_timer_handler()
	// returns LV_NO_TIMER_READY (0xFFFFFFFF) when NO timer is scheduled at
	// all -- every one of them paused, which is exactly what the standby path
	// arranges. Multiplied by 1000 in 32-bit arithmetic that wraps to about
	// 2295 seconds, so uncapped the player would go deaf and blind for
	// thirty-eight minutes: the panel frozen on whatever it last drew, touches
	// unread (the input device is polled by a timer too), the clock stopped.
	//
	// A quarter of a second is the ceiling because that is the standby budget
	// this player runs to: four wakeups a second with nothing to do.
	//
	// The wait is a poll() on the gui_post wake descriptor rather than a
	// usleep() (see gui.c), so a thread that posts wakes the loop at once and
	// nothing wakes it while the queue is empty. With no descriptor (eventfd
	// not opened) poll() on a negative fd is exactly a timed sleep, and the
	// bridge timer polls fast in that case.
	watchdog_start();

	printf("Entering main event loop...\n");
	while (running) {
		ui_heartbeat++;
		uint32_t time_till_next = lv_timer_handler();
		power_keep_animations_paused();
		if (time_till_next > MAIN_LOOP_MAX_SLEEP_MS) {
			time_till_next = MAIN_LOOP_MAX_SLEEP_MS; // also catches LV_NO_TIMER_READY
		}

		struct pollfd wake = {.fd = gui_post_wake_fd(), .events = POLLIN};
		if (poll(&wake, 1, (int)time_till_next) > 0) {
			// Something was posted: drain the queue now instead of waiting
			// for the bridge's own timer to come round.
			gui_post_service();
		}
	}

	printf("\n");

#ifndef HOST_BUILD
	// Stopped with SIGINT: adbd's reboot (adb_reboot_prepare.sh) asks this way,
	// after taking sonix_launch away so the exit is not followed by a reboot
	// of its own. The same release as the power menu's Restart, so the
	// databases are closed and the card is unmounted before adbd reboots.
	printf("stopping: releasing the card for a reboot\n");
	fflush(stdout);
	powermenu_release_for_reboot();
#endif

	return 0;
}
