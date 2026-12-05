#include "wifitransfer.h"

#include "src/system/core/respath.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>

#include "src/system/net/mdns.h"
#include "src/system/device/system.h"
#include "src/system/net/webstrings.h"
#include "src/system/net/webcgi.h"
#include "src/system/net/wifi.h"
#include "src/system/core/lang.h"
#include "src/system/core/logging.h"
#include "src/system/core/utils.h"

// The port is the stock player's, and it is not arbitrary: HiBy's phone app
// looks for the beacon on it, and the address printed on screen has to be the
// one the firmware's own page is served from or nothing else about this
// matches.
#define WT_PORT 4399

// And the port the same page is served on for people typing the name, where a
// ":4399" would defeat the point of having a name at all.
#define WT_PORT_NAMED 80

// What the page answers to on the network: http://sonix-transfer.local
#define WT_MDNS_NAME "sonix-transfer"

#define THTTPD_BIN "/usr/bin/thttpd"

#define WEB_ROOT "/usr/share/web" // read-only, as the image ships it

// The page's config.json is a link to this, in the image. In /tmp: it is
// written on every start, and there is no reason to spend flash on it.
#define PAGE_CONFIG "/tmp/sonix-web.json"

// The blue the page ships with (web/index.html), until the interface says.
#define ACCENT_DEFAULT 0x3584e4u

// In /tmp on purpose: both are rewritten on every start and there is no reason
// to spend a flash erase block on them.
#define CONF_PATH "/tmp/sonix-thttpd.conf"
#define CONF_NAMED "/tmp/sonix-thttpd-80.conf"

// Where the CGI programs look for the card. Not a choice: it is compiled into
// all six of them, along with sd_1 and the two udisk names.
#define CGI_CARD_ROOT "/data/mnt/sd_0"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_enabled;
static bool g_card_bound;

// ---------------------------------------------------------------------------
// running things
// ---------------------------------------------------------------------------

// fork+exec, never a shell: nothing here takes a string from the user, but the
// habit is what keeps it that way.
static int run(const char *path, char *const argv[]) {
	pid_t pid = fork();
	if (pid < 0) {
		perror("wifitransfer: fork");
		return -1;
	}
	if (pid == 0) {
		logging_child_stdio(); // thttpd and the UDP server stay running
		execv(path, argv);
		_exit(127);
	}

	int status = 0;
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			return -1;
		}
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool process_running(const char *name) {
	DIR *proc = opendir("/proc");
	if (!proc) {
		return false;
	}

	bool found = false;
	struct dirent *de;

	while (!found && (de = readdir(proc)) != NULL) {
		if (de->d_name[0] < '0' || de->d_name[0] > '9') {
			continue; // not a pid
		}

		char path[320];
		snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);

		FILE *f = fopen(path, "r");
		if (!f) {
			continue;
		}

		char comm[64] = "";
		if (fgets(comm, sizeof(comm), f)) {
			comm[strcspn(comm, "\r\n")] = '\0';
			found = (strcmp(comm, name) == 0);
		}
		fclose(f);
	}

	closedir(proc);
	return found;
}

static bool exists(const char *path) { return access(path, F_OK) == 0; }

// ---------------------------------------------------------------------------
// putting the card where the CGIs will find it
//
// The six CGI programs have their four paths compiled in -- /data/mnt/sd_0,
// /data/mnt/sd_1, /data/mnt/udisk_0, /data/mnt/udisk_1 -- and there is no way
// to tell them about another one.
//
// HiBy OS has three names for the same directory (/mnt, /data/mnt,
// /usr/data/mnt) and which of them are symlinks to which differs between
// builds. This player mounts the card on whichever of the three it finds, which
// on this firmware is /mnt/sd_0 -- a different directory from /data/mnt/sd_0,
// so the CGIs would read an empty one.
//
// Rather than guess at the symlink layout, the mount point is bound into place:
// same directory, two names, no copying and no second mount of the card itself.
// It goes away with the server.
// ---------------------------------------------------------------------------

static bool same_directory(const char *a, const char *b) {
	struct stat sa, sb;
	if (stat(a, &sa) != 0 || stat(b, &sb) != 0) {
		return false;
	}
	return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static void bind_card(void) {
	const char *root = storage_sd_root();
	if (!root || !root[0]) {
		printf("wifitransfer: no card mounted; the page will have nothing to show\n");
		return;
	}

	if (same_directory(root, CGI_CARD_ROOT)) {
		return; // already one and the same: nothing to do
	}

	mkdir("/data", 0755);
	mkdir("/data/mnt", 0755);
	mkdir(CGI_CARD_ROOT, 0755);

	if (mount(root, CGI_CARD_ROOT, NULL, MS_BIND, NULL) == 0) {
		g_card_bound = true;
		printf("wifitransfer: %s is also %s now (bind mount)\n", root, CGI_CARD_ROOT);
	} else {
		printf("wifitransfer: cannot bind %s onto %s: %s\n", root, CGI_CARD_ROOT, strerror(errno));
	}
}

static void unbind_card(void) {
	if (!g_card_bound) {
		return;
	}

	if (umount(CGI_CARD_ROOT) != 0 && umount2(CGI_CARD_ROOT, MNT_DETACH) != 0) {
		printf("wifitransfer: cannot unbind %s: %s\n", CGI_CARD_ROOT, strerror(errno));
	}
	g_card_bound = false;
}

// ---------------------------------------------------------------------------
// the document root
//
// /usr/share/web, served as the image ships it, read-only:
//
//   index.html     the page (web/build/index.html, which Buildroot's
//                  sonix-player package installs)
//   list, upload, download, create, move, delete, sonix-list
//                  links to /usr/bin/sonix_webcgi, which answers them
//                  (webcgi.h)
//   fonts/         default.otf and bold.otf, links to the faces the player
//                  draws with
//   config.json    a link to PAGE_CONFIG, the one thing written at runtime:
//                  the page's text in the device's language and its accent
//   hostname       the device's name (assets), for the page and the beacon
// ---------------------------------------------------------------------------

// The accent the page should wear, as 0xRRGGBB. Set from the interface before
// the server comes up, so the browser gets the colour the device is actually
// wearing rather than the blue the page was written in.
static uint32_t accent_rgb = ACCENT_DEFAULT;

void wifitransfer_set_accent(uint32_t rgb) { accent_rgb = rgb & 0xFFFFFFu; }

// The pressed shade: the same colour at four fifths, which is how the page
// derives its own and close enough to what the interface does.
static uint32_t accent_pressed(uint32_t rgb) {
	uint32_t r = ((rgb >> 16) & 0xFF) * 4 / 5;
	uint32_t g = ((rgb >> 8) & 0xFF) * 4 / 5;
	uint32_t b = (rgb & 0xFF) * 4 / 5;
	return (r << 16) | (g << 8) | b;
}

static void json_string(FILE *f, const char *s) {
	fputc('"', f);
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (*p == '"' || *p == '\\') {
			fputc('\\', f);
			fputc(*p, f);
		} else if (*p < 0x20) {
			fprintf(f, "\\u%04x", *p);
		} else {
			fputc(*p, f);
		}
	}
	fputc('"', f);
}

// config.json: every string the page shows (webstrings.h, the keys its markers
// were built from), translated into the device's language, and the accent.
// Written whole to a temporary and renamed, so the page never reads half of
// it; readable by all, or thttpd will not serve it.
static bool write_page_config(void) {
	const char *tmp = PAGE_CONFIG ".tmp";
	FILE *f = fopen(tmp, "w");
	if (!f) {
		printf("wifitransfer: cannot write %s: %s\n", tmp, strerror(errno));
		return false;
	}

	fprintf(f, "{\"accent\":\"#%06x\",\"accentPressed\":\"#%06x\",\"strings\":{", (unsigned)accent_rgb,
			(unsigned)accent_pressed(accent_rgb));
	for (unsigned i = 0; WEBPAGE_STRINGS[i]; i++) {
		if (i) {
			fputc(',', f);
		}
		json_string(f, WEBPAGE_STRINGS[i]);
		fputc(':', f);
		json_string(f, tr(WEBPAGE_STRINGS[i]));
	}
	fputs("}}\n", f);

	bool ok = !ferror(f);
	if (fclose(f) != 0) {
		ok = false;
	}
	ok = ok && chmod(tmp, 0644) == 0 && rename(tmp, PAGE_CONFIG) == 0;
	if (!ok) {
		unlink(tmp);
	}

	printf("wifitransfer: %s (accent #%06x, %s): %s\n", PAGE_CONFIG, (unsigned)accent_rgb, lang_current(),
		   ok ? "ok" : "FAILED");
	return ok;
}

// Everything /etc/thttpd.conf says, with a cgipat of the extension-less names
// the page asks for (webcgi.h) in place of its **.cgi. Without it every button
// on the page answers 403.
//
// One of these per port, because thttpd binds one port per process.
static bool write_config(const char *web_root, int port, const char *conf_path, const char *pidfile) {
	FILE *f = fopen(conf_path, "w");
	if (!f) {
		printf("wifitransfer: cannot write %s: %s\n", conf_path, strerror(errno));
		return false;
	}

	fprintf(f, "dir=%s\n", web_root);
	fprintf(f, "user=root\n");
	fprintf(f, "port=%d\n", port);
	fprintf(f, "pidfile=%s\n", pidfile);
	fprintf(f, "logfile=/dev/null\n");
	fprintf(f, "cgipat=list|upload|download|create|move|delete|sonix-list\n");

	// Nothing served here may be cached without asking first: a new firmware
	// brings a new page at the same URL, and config.json changes with every
	// start. The <meta> tag in the document is not enough: it is advice, and
	// it arrives only once the document has been fetched. This is a header.
	fprintf(f, "max_age=0\n");

	// And the line without which `sonix-list` answers 403 every single time.
	//
	// thttpd resolves symlinks in the requested path itself, and refuses
	// anything that ends up outside the document root -- "The requested URL
	// resolves to a file outside the permitted web server directory tree".
	// Every CGI name is such a symlink, to /usr/bin/sonix_webcgi, and so are
	// the fonts and config.json.
	//
	// Nothing is given away by switching it off here that the server does not
	// already give away: it runs as root, without chroot, without a password,
	// and lets anyone on the network change the card. It also only exists
	// while the transfer page is open.
	fprintf(f, "nosymlinkcheck\n");

	fclose(f);
	return true;
}

// thttpd forks into the background and the parent exits 0, so the exit status
// only says it got that far.
static bool start_thttpd(const char *web_root, int port, const char *conf_path, const char *pidfile) {
	if (!write_config(web_root, port, conf_path, pidfile)) {
		return false;
	}

	char *const argv[] = {(char *)"thttpd", (char *)"-C", (char *)conf_path, NULL};
	int rc = run(THTTPD_BIN, argv);

	printf("wifitransfer: thttpd on port %d (root %s) -> %d\n", port, web_root, rc);
	return rc == 0;
}

// ---------------------------------------------------------------------------
// the beacon HiBy's phone app looks for
//
// What the firmware's closed /usr/bin/udp_server did, and all it did: from
// port 4399, to 255.255.255.255:4399, every two seconds,
//
//     {"deviceName":"<name>","version":"1.2"}
//
// <name> being the first word of /usr/share/web/hostname (at most 32
// characters; "HiBy-dirty" when the file is missing or empty). It never
// read anything back. A thread here instead of a program: no process to start,
// find again or kill by name.
// ---------------------------------------------------------------------------

#define BEACON_NAME_PATH WEB_ROOT "/hostname"
#define BEACON_NAME_FALLBACK "HiBy-dirty"
#define BEACON_VERSION "1.2"
#define BEACON_EVERY_SECS 2

static pthread_mutex_t beacon_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t beacon_wake = PTHREAD_COND_INITIALIZER;
static pthread_t beacon_thread;
static bool beacon_live;
static bool beacon_stop;

static void beacon_name(char *out, size_t size) {
	char name[33] = "";
	FILE *f = fopen(BEACON_NAME_PATH, "r");
	if (f) {
		if (fscanf(f, "%32s", name) != 1) {
			name[0] = '\0';
		}
		fclose(f);
	}
	snprintf(out, size, "%s", name[0] ? name : BEACON_NAME_FALLBACK);
}

static void *beacon_worker(void *unused) {
	(void)unused;
	thread_be_background("wt beacon");

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("wifitransfer: beacon socket");
		return NULL;
	}
	int on = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
	// Bound to the port as the stock one was, so the app sees it come from
	// 4399. SO_REUSEADDR so that a beacon just stopped does not keep the next
	// one off it; failing to bind only changes the source port.
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(WT_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
	if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
		perror("wifitransfer: beacon bind");
	}

	char name[40];
	beacon_name(name, sizeof(name));
	char message[128];
	int len = snprintf(message, sizeof(message), "{\"deviceName\":\"%s\",\"version\":\"" BEACON_VERSION "\"}", name);
	printf("wifitransfer: beacon as \"%s\"\n", name);

	struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(WT_PORT), .sin_addr.s_addr = htonl(INADDR_BROADCAST)};

	pthread_mutex_lock(&beacon_lock);
	while (!beacon_stop) {
		pthread_mutex_unlock(&beacon_lock);
		// No route yet (Wi-Fi still associating) is not worth a line every
		// two seconds: the next one goes out regardless.
		sendto(fd, message, (size_t)len, 0, (struct sockaddr *)&to, sizeof(to));
		pthread_mutex_lock(&beacon_lock);

		struct timespec until;
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += BEACON_EVERY_SECS;
		while (!beacon_stop && pthread_cond_timedwait(&beacon_wake, &beacon_lock, &until) == 0) {
		}
	}
	pthread_mutex_unlock(&beacon_lock);

	close(fd);
	return NULL;
}

// Both called with `lock` held, from start_server()/stop_server().
static void beacon_start(void) {
	if (beacon_live) {
		return;
	}
	beacon_stop = false;
	beacon_live = pthread_create(&beacon_thread, NULL, beacon_worker, NULL) == 0;
}

static void beacon_end(void) {
	if (!beacon_live) {
		return;
	}
	pthread_mutex_lock(&beacon_lock);
	beacon_stop = true;
	pthread_cond_signal(&beacon_wake);
	pthread_mutex_unlock(&beacon_lock);
	pthread_join(beacon_thread, NULL);
	beacon_live = false;
}

// ---------------------------------------------------------------------------
// up and down
// ---------------------------------------------------------------------------

static void stop_server(void) {
	mdns_stop();
	beacon_end();

	// thttpd by name, so both instances go, and then any CGI a browser left
	// running -- an upload in the middle of a file, say, which takes its
	// half-written copy away when it is told to stop. They run under their
	// URL's name ("upload"), which is also how killall finds them; nothing else
	// on the device is called that. (The firmware's cgic_disable did the same
	// for its own programs' names.)
	{
		char *const argv[] = {(char *)"killall", (char *)"thttpd", NULL};
		run("/usr/bin/killall", argv);
	}
	for (unsigned i = 0; webcgi_names[i]; i++) {
		char *const argv[] = {(char *)"killall", (char *)webcgi_names[i], NULL};
		run("/usr/bin/killall", argv);
	}

	// After the programs that were reading through it, not before.
	unbind_card();
}

static bool start_server(void) {
	bind_card();

	// The beacon first, the way cgic_enable orders them. Only how HiBy's app
	// finds the player: a typed address does not need it. Running already is
	// fine, and so is a server that is already up.
	beacon_start();

	if (process_running("thttpd")) {
		return true; // already up; nothing to do
	}

	write_page_config();
	const char *web_root = WEB_ROOT;

	// Two instances, and the reason is the name.
	//
	// A .local name resolves to an address, and nothing more: mDNS has no way to
	// say "and the port is 4399". So for "http://sonix-transfer.local" to work
	// with nothing typed after it, something has to be on port 80.
	//
	// 4399 stays as well, because that is the port HiBy's own phone app expects
	// after finding the beacon, and there is no reason to break it.
	start_thttpd(web_root, WT_PORT_NAMED, CONF_NAMED, "/var/run/thttpd-80.pid");
	start_thttpd(web_root, WT_PORT, CONF_PATH, "/var/run/thttpd.pid");

	for (int i = 0; i < 20 && !process_running("thttpd"); i++) {
		usleep(100 * 1000);
	}

	bool up = process_running("thttpd");
	printf("wifitransfer: thttpd %s\n", up ? "up" : "NOT RUNNING");

	// And the name itself. Failing to publish it is not failing to serve: the
	// page's address still works, which is why the player's screen shows both.
	if (up) {
		mdns_start(WT_MDNS_NAME, WT_PORT_NAMED);
	}

	return up;
}

static void apply(bool on) {
	pthread_mutex_lock(&lock);
	if (on) {
		start_server();
	} else {
		stop_server();
	}
	pthread_mutex_unlock(&lock);
}

static void *apply_thread(void *arg) {
	apply(arg != NULL);
	return NULL;
}

// ---------------------------------------------------------------------------
// public
// ---------------------------------------------------------------------------

bool wifitransfer_available(void) { return exists(THTTPD_BIN) && exists(WEB_ROOT "/index.html"); }

// Bumped by every change of intent, so the cached answer below is thrown away
// rather than outliving the toggle by up to a second.
static uint32_t running_cache_generation;

void wifitransfer_set_enabled(bool on) {
	g_enabled = on;
	running_cache_generation++;

	if (!wifitransfer_available()) {
		return;
	}

	pthread_t thread;
	if (pthread_create(&thread, NULL, apply_thread, on ? (void *)1 : NULL) != 0) {
		apply(on); // no thread to be had: do it here rather than not at all
		return;
	}
	pthread_detach(thread);
}

bool wifitransfer_get_enabled(void) { return g_enabled; }

// Whether the server is up.
//
// Cached for a second, because the answer costs a walk of /proc -- an opendir
// and one open+read per process -- and the transfer page asks twice a second
// for as long as it is open. On a single core with an upload running, that is
// work taken from the upload to answer a question whose answer changes about
// once a session.
#define WT_RUNNING_CACHE_MS 1000

bool wifitransfer_running(void) {
	static bool cached;
	static uint32_t cached_at;
	static bool have;
	static uint32_t cached_generation;

	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint32_t now = (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);

	if (have && cached_generation == running_cache_generation && (uint32_t)(now - cached_at) < WT_RUNNING_CACHE_MS) {
		return cached;
	}
	cached_generation = running_cache_generation;
	cached = process_running("thttpd");
	cached_at = now;
	have = true;
	return cached;
}

void wifitransfer_url(char *out, int size) {
	if (!out || size <= 0) {
		return;
	}
	out[0] = '\0';

	if (!mdns_running()) {
		return;
	}

	char host[80];
	mdns_hostname(host, sizeof(host));
	if (!host[0]) {
		return;
	}

	// No port: that is the whole point of the name, and why there is a thttpd
	// on 80 for it to land on.
	snprintf(out, (size_t)size, "http://%s", host);
}

void wifitransfer_address(char *out, int size) {
	if (!out || size <= 0) {
		return;
	}
	out[0] = '\0';

	// The kernel's answer rather than the supplicant's, for the same reason the
	// page's own link test uses it: a status poll that lands mid-scan comes back
	// with no address while the server is happily serving on one.
	char ip[INET_ADDRSTRLEN];
	if (!wifi_interface_address(ip, sizeof(ip))) {
		return;
	}

	// Also without a port, for the same reason.
	snprintf(out, (size_t)size, "http://%s", ip);
}

void wifitransfer_watchdog(void) {
	if (!g_enabled || !wifitransfer_available() || process_running("thttpd")) {
		return;
	}

	printf("wifitransfer: the server went away; starting it again\n");
	wifitransfer_set_enabled(true);
}
