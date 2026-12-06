#include "wgsettings.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "lvgl/lvgl.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"

lv_obj_t *wgsettings_screen;

static lv_obj_t *status_label;
static lv_obj_t *detail_label;
static lv_obj_t *action_name;
static bool wg_connected;

static bool file_exists(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	fclose(f);
	return true;
}

static bool cmd_ok(const char *cmd) {
	int rc = system(cmd);
	return rc == 0;
}

static void read_cmd_line(const char *cmd, char *out, size_t out_size) {
	if (!out || out_size == 0) return;
	out[0] = '\0';
	FILE *p = popen(cmd, "r");
	if (!p) return;
	if (fgets(out, (int)out_size, p)) {
		size_t n = strlen(out);
		while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
	}
	pclose(p);
}

static void read_file_line(const char *path, char *out, size_t out_size) {
	if (!out || out_size == 0) return;
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) return;
	if (fgets(out, (int)out_size, f)) {
		size_t n = strlen(out);
		while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
	}
	fclose(f);
}

static const char *find_script(const char *name) {
	static char path[256];
	const char *candidates[] = {
		"/mnt/sd_0/%s",
		"/usr/data/wireguard/%s",
		"/usr/bin/%s",
		NULL
	};
	for (int i = 0; candidates[i]; i++) {
		snprintf(path, sizeof(path), candidates[i], name);
		if (access(path, X_OK) == 0) return path;
	}
	/* fall back to name in PATH */
	return name;
}

static bool wg_has_config(void) {
	const char *cfg = getenv("SONIX_WG_CONFIG");
	if (cfg && *cfg) return file_exists(cfg);
	return file_exists("/usr/data/wireguard/wg0.conf") || file_exists("/mnt/sd_0/wg0.conf") || file_exists("/mnt/sd_0/wireguard/wg0.conf");
}

static bool wg_is_up(void) {
	if (cmd_ok("ip link show wg0 >/dev/null 2>&1")) return true;
	if (cmd_ok("wg show wg0 >/dev/null 2>&1")) return true;
	return false;
}

static int run_cmd(const char *cmd) {
	pid_t pid = fork();
	if (pid == 0) {
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	if (pid > 0) {
		int st = 0;
		waitpid(pid, &st, 0);
		if (WIFEXITED(st)) return WEXITSTATUS(st);
		return 1;
	}
	return 1;
}

static void set_status(const char *status, const char *detail) {
	lv_label_set_text(status_label, status ? status : "");
	lv_label_set_text(detail_label, detail ? detail : "");
}

static void refresh_status(void) {
	char detail[256] = "";
	if (!wg_has_config()) {
		wg_connected = false;
		set_status("No config", "");
		if (action_name) lv_label_set_text(action_name, "Connect");
		return;
	}
	wg_connected = wg_is_up();
	if (wg_connected) {
		char addr[128] = "";
		read_cmd_line("ip -4 -o addr show dev wg0 2>/dev/null | awk '{print $4}' | head -n1", addr, sizeof(addr));
		set_status("Connected", addr[0] ? addr : "");
		if (action_name) lv_label_set_text(action_name, "Disconnect");
	} else {
		set_status("Disconnected", "");
		if (action_name) lv_label_set_text(action_name, "Connect");
	}
}

void wgsettings_update(void) {
	if (!status_label) return;
	refresh_status();
}

static void action_cb(lv_event_t *e) {
	(void)e;
	/* simulator/demo: if wg tools are unavailable, toggle visual state */
	if (!cmd_ok("command -v wg >/dev/null 2>&1") && !file_exists("/usr/bin/wg")) {
		wg_connected = !wg_connected;
		if (wg_connected) {
			set_status("Connected", "10.7.0.2/24");
			if (action_name) lv_label_set_text(action_name, "Disconnect");
		} else {
			set_status(wg_has_config() ? "Disconnected" : "No config", "");
			if (action_name) lv_label_set_text(action_name, "Connect");
		}
		return;
	}

	char cmd[512];
	const char *script;
	int rc;
	if (wg_connected) {
		script = find_script("wg-down");
		snprintf(cmd, sizeof(cmd), "%s >/tmp/wg-ui.log 2>&1", script);
	} else {
		script = find_script("wg-up");
		snprintf(cmd, sizeof(cmd), "%s >/tmp/wg-ui.log 2>&1", script);
	}
	rc = run_cmd(cmd);
	refresh_status();
	if (!wg_connected && !strstr(lv_label_get_text(status_label), "Connected")) {
		/* show failure reason if available */
		char err[160] = "";
		read_file_line("/tmp/wg-ui.log", err, sizeof(err));
		if (err[0]) {
			set_status("Disconnected", err);
		} else if (rc != 0) {
			char msg[64];
			snprintf(msg, sizeof(msg), "Error (exit %d)", rc);
			set_status("Disconnected", msg);
		}
	}
}

static void screen_loaded_cb(lv_event_t *e) {
	(void)e;
	refresh_status();
}

void wgsettings_init(gui_config_t *cfg) {
	(void)cfg;
	lv_obj_t *container = settingsrow_page(wgsettings_screen, cfg, "WireGuard");

	status_label = lv_label_create(container);
	lv_obj_add_style(status_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(status_label, &font_ui_26, 0);
	lv_obj_set_width(status_label, lv_pct(100));
	lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(status_label, "");

	detail_label = lv_label_create(container);
	lv_obj_add_style(detail_label, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_label, &font_ui_26, 0);
	lv_obj_set_width(detail_label, lv_pct(100));
	lv_obj_set_style_text_align(detail_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_pad_bottom(detail_label, 12, 0);
	lv_label_set_long_mode(detail_label, LV_LABEL_LONG_WRAP);
	lv_label_set_text(detail_label, "");

	lv_obj_t *action_row = settingsrow_add(container, "Connect", NULL, action_cb, NULL);
	if (action_row) {
		action_name = lv_obj_get_child(action_row, 0);
	}

	lv_obj_t *hint = lv_label_create(container);
	lv_obj_add_style(hint, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(hint, &font_ui_20, 0);
	lv_obj_set_width(hint, lv_pct(100));
	lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
	lv_label_set_text(hint, "Config: /usr/data/wireguard/wg0.conf\n(No autostart without config. SD fallback: /mnt/sd_0/wg0.conf)");

	lv_obj_add_event_cb(wgsettings_screen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	refresh_status();
}
