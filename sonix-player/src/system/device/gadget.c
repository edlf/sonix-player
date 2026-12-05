#include "gadget.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/core/utils.h"

// dir/name into out, or name alone when dir is NULL. False when it does not
// fit: a path cut short would name some other file.
static bool join(char *out, size_t size, const char *dir, const char *name) {
	int n = dir ? snprintf(out, size, "%s/%s", dir, name) : snprintf(out, size, "%s", name);
	return n >= 0 && (size_t)n < size;
}

bool gadget_attr(const char *dir, const char *name, const char *value) {
	char path[PATH_MAX];
	if (!join(path, sizeof(path), dir, name)) {
		return false;
	}

	FILE *f = fopen(path, "w");
	if (!f) {
		return false;
	}
	bool ok = fprintf(f, "%s\n", value) >= 0;
	if (fclose(f) != 0) {
		ok = false; // a driver refusing the value says so here, at the flush
	}
	return ok;
}

bool gadget_configfs_mount(void) {
	if (access(GADGET_ROOT, F_OK) == 0) {
		return true;
	}
	if (mount("none", GADGET_CONFIGFS, "configfs", 0, NULL) != 0 && errno != EBUSY) {
		fprintf(stderr, "usb: mounting configfs: %s\n", strerror(errno));
		return false;
	}
	return access(GADGET_ROOT, F_OK) == 0;
}

bool gadget_mkdirs(const char *dir, const char *sub) {
	char path[PATH_MAX];
	if (!join(path, sizeof(path), sub ? dir : NULL, sub ? sub : dir)) {
		return false;
	}

	// Every component in turn, as mkdir -p does. In configfs a directory that
	// exists may still refuse to be made again with EEXIST: that is success.
	for (char *p = path + 1;; p++) {
		if (*p == '/' || *p == '\0') {
			char saved = *p;
			*p = '\0';
			if (mkdir(path, 0755) != 0 && errno != EEXIST) {
				return false;
			}
			*p = saved;
			if (saved == '\0') {
				break;
			}
		}
	}
	return true;
}

bool gadget_link(const char *dir, const char *function, const char *config) {
	char target[PATH_MAX];
	char link[PATH_MAX];
	snprintf(target, sizeof(target), "%s/functions/%s", dir, function);
	snprintf(link, sizeof(link), "%s/configs/%s/%s", dir, config, function);

	struct stat st;
	if (lstat(link, &st) == 0) {
		return true;
	}
	return symlink(target, link) == 0;
}

void gadget_remove_function(const char *dir, const char *function, const char *config) {
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/configs/%s/%s", dir, config, function);
	unlink(path);
	snprintf(path, sizeof(path), "%s/functions/%s", dir, function);
	rmdir(path);
}

bool gadget_first_udc(char *out, size_t out_size) {
	DIR *dir = opendir("/sys/class/udc");
	if (!dir) {
		return false;
	}
	bool found = false;
	struct dirent *de;
	while (!found && (de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}
		snprintf(out, out_size, "%s", de->d_name);
		found = true;
	}
	closedir(dir);
	return found;
}

bool gadget_is_bound(const char *dir) {
	char path[PATH_MAX];
	if (!join(path, sizeof(path), dir, "UDC")) {
		return false;
	}
	char *content = read_file_content(path);
	if (!content) {
		return false;
	}
	bool bound = false;
	for (const char *c = content; *c; c++) {
		if (isalnum((unsigned char)*c)) {
			bound = true;
			break;
		}
	}
	free(content);
	return bound;
}

bool gadget_bind(const char *dir) {
	if (gadget_is_bound(dir)) {
		return true;
	}
	char udc[NAME_MAX + 1];
	if (!gadget_first_udc(udc, sizeof(udc))) {
		return false;
	}
	return gadget_attr(dir, "UDC", udc);
}

bool gadget_unbind(const char *dir) { return gadget_attr(dir, "UDC", ""); }

void gadget_unbind_all(void) {
	DIR *root = opendir(GADGET_ROOT);
	if (!root) {
		return;
	}
	struct dirent *de;
	while ((de = readdir(root)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}
		char dir[PATH_MAX];
		snprintf(dir, sizeof(dir), GADGET_ROOT "/%s", de->d_name);
		gadget_unbind(dir);
	}
	closedir(root);
}

void gadget_log_udc_state(void) {
	DIR *dir = opendir("/sys/class/udc");
	if (!dir) {
		return;
	}
	struct dirent *de;
	while ((de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}
		char path[PATH_MAX];
		snprintf(path, sizeof(path), "/sys/class/udc/%s/state", de->d_name);
		char *state = read_file_content(path);
		if (state) {
			state[strcspn(state, "\r\n")] = '\0';
		}
		fprintf(stderr, "usb: udc %s: %s\n", de->d_name, state ? state : "?");
		free(state);
	}
	closedir(dir);
}
