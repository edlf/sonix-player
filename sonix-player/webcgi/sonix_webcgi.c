// sonix_webcgi: the Wi-Fi transfer page's CGI programs, one program for all
// of them. thttpd runs it under the name of the URL it answers; see
// src/system/net/webcgi.h for the requests and why they are what they are.
//
// A program of its own, not part of the player: libc only, so a request
// starts something of a few dozen kB rather than the whole player with its
// libraries.

#define _GNU_SOURCE // nftw

#include "src/system/net/webcgi.h"

#include <stdbool.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// The root the stock CGI programs were allowed to touch, compiled into them
// and repeated here: these answer the same URLs, so they apply the same rule.
// Nothing outside /data/mnt is any of the web page's business. Overridable for
// testing off the device.
#ifndef CGI_ROOT
#define CGI_ROOT "/data/mnt/"
#endif

#define MAX_PATH 1024

// The largest url-encoded form accepted (move, delete, create). Two paths and
// their names, encoded three bytes a byte at worst, fit many times over.
#define MAX_FORM (16 * 1024)

// Upload and download move data in pieces this size.
#define IO_CHUNK (64 * 1024)

enum action { ACT_NONE, ACT_LIST, ACT_UPLOAD, ACT_DOWNLOAD, ACT_CREATE, ACT_MOVE, ACT_DELETE };

static enum action g_action = ACT_NONE;

// ---------------------------------------------------------------------------
// decoding
// ---------------------------------------------------------------------------

static int hexval(char c) {
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

// %20 -> space, + -> space, in place.
static void url_decode(char *s) {
	char *out = s;

	for (char *in = s; *in; in++) {
		if (*in == '+') {
			*out++ = ' ';
		} else if (*in == '%' && hexval(in[1]) >= 0 && hexval(in[2]) >= 0) {
			*out++ = (char)((hexval(in[1]) << 4) | hexval(in[2]));
			in += 2;
		} else {
			*out++ = *in;
		}
	}
	*out = '\0';
}

// Writes the decoded value of `key` from a query string (or a url-encoded
// form, which is the same thing) into `out`. False if the key is not there,
// or if its value does not fit: a path cut short is a different path.
static bool query_value(const char *query, const char *key, char *out, size_t size) {
	size_t key_len = strlen(key);

	for (const char *at = query; at && *at;) {
		const char *amp = strchr(at, '&');
		size_t pair_len = amp ? (size_t)(amp - at) : strlen(at);

		if (pair_len > key_len && at[key_len] == '=' && strncmp(at, key, key_len) == 0) {
			size_t value_len = pair_len - key_len - 1;
			if (value_len >= size) {
				return false;
			}
			memcpy(out, at + key_len + 1, value_len);
			out[value_len] = '\0';
			url_decode(out);
			return true;
		}

		at = amp ? amp + 1 : NULL;
	}

	return false;
}

// ---------------------------------------------------------------------------
// output
// ---------------------------------------------------------------------------

// JSON string escaping. FAT and exFAT forbid quotes and backslashes in names,
// so a card should never produce one, but this reads a real directory and any
// name it finds must still come out as valid JSON.
static void print_json_string(const char *s) {
	putchar('"');
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		switch (*p) {
		case '"':
			fputs("\\\"", stdout);
			break;
		case '\\':
			fputs("\\\\", stdout);
			break;
		case '\n':
			fputs("\\n", stdout);
			break;
		case '\r':
			fputs("\\r", stdout);
			break;
		case '\t':
			fputs("\\t", stdout);
			break;
		default:
			if (*p < 0x20) {
				printf("\\u%04x", *p);
			} else {
				putchar((char)*p); // UTF-8 passes through untouched
			}
			break;
		}
	}
	putchar('"');
}

// The page only looks at the status: anything outside 2xx is a failure, and
// "HTTP <status>" is what it shows. The body is for whoever reads the log.
static int fail_with(int status, const char *reason, const char *why) {
	printf("Status: %d %s\r\n", status, reason);
	printf("Content-Type: application/json; charset=utf-8\r\n");
	printf("Cache-Control: no-store\r\n\r\n");
	printf("{\"error\":");
	print_json_string(why);
	printf("}\n");
	return 1;
}

static int bad_request(const char *why) { return fail_with(400, "Bad Request", why); }
static int not_found(const char *why) { return fail_with(404, "Not Found", why); }
static int conflict(const char *why) { return fail_with(409, "Conflict", why); }
static int server_error(const char *why) { return fail_with(500, "Internal Server Error", why); }

static int ok_path(const char *path) {
	printf("Content-Type: application/json; charset=utf-8\r\n");
	printf("Cache-Control: no-store\r\n\r\n");
	printf("{\"path\":");
	print_json_string(path);
	printf("}\n");
	return 0;
}

// ---------------------------------------------------------------------------
// paths
// ---------------------------------------------------------------------------

// Below /data/mnt, with no "." or ".." component anywhere -- not just "/../"
// in the middle, also a trailing "/..". This runs as root (thttpd's user= says
// so), so without it the page could ask for /etc. Trailing slashes come off.
//
// `min_depth` is how many components below /data/mnt the path must have.
// Reading wants 1 (the card itself, /data/mnt/sd_0); anything that changes the
// card wants 2, so that the card's own mount point can never be deleted,
// renamed or made -- "delete /data/mnt/sd_0" would otherwise empty the card.
static bool clean_path(char *path, int min_depth) {
	if (strncmp(path, CGI_ROOT, strlen(CGI_ROOT)) != 0) {
		return false;
	}

	size_t len = strlen(path);
	while (len > 1 && path[len - 1] == '/') {
		path[--len] = '\0';
	}

	int depth = 0;
	for (const char *at = path + strlen(CGI_ROOT); *at;) {
		const char *slash = strchr(at, '/');
		size_t n = slash ? (size_t)(slash - at) : strlen(at);

		if ((n == 1 && at[0] == '.') || (n == 2 && at[0] == '.' && at[1] == '.')) {
			return false;
		}
		if (n > 0) {
			depth++;
		}
		at = slash ? slash + 1 : at + n;
	}

	return depth >= min_depth;
}

// A name as a browser sends it for an upload: the last component of whatever
// it gave (old browsers send the whole client-side path), and nothing that
// would step out of the folder it is going into.
static bool clean_name(char *name) {
	char *last = name;
	for (char *p = name; *p; p++) {
		if (*p == '/' || *p == '\\') {
			last = p + 1;
		}
	}
	memmove(name, last, strlen(last) + 1);

	return name[0] && strcmp(name, ".") != 0 && strcmp(name, "..") != 0;
}

static bool exists(const char *path) {
	struct stat st;
	return lstat(path, &st) == 0;
}

// ---------------------------------------------------------------------------
// request bodies
// ---------------------------------------------------------------------------

static long long content_length(void) {
	const char *s = getenv("CONTENT_LENGTH");
	if (!s || !*s) {
		return -1;
	}
	char *end;
	long long n = strtoll(s, &end, 10);
	return (*end || n < 0) ? -1 : n;
}

// The url-encoded form of a POST, NUL-terminated, or the query string for any
// other method. NULL if there is none or it will not fit.
static char *read_form(void) {
	const char *method = getenv("REQUEST_METHOD");
	if (!method || strcmp(method, "POST") != 0) {
		const char *query = getenv("QUERY_STRING");
		return strdup(query ? query : "");
	}

	long long len = content_length();
	if (len < 0 || len > MAX_FORM) {
		return NULL;
	}

	char *body = malloc((size_t)len + 1);
	if (!body) {
		return NULL;
	}

	size_t got = 0;
	while (got < (size_t)len) {
		size_t n = fread(body + got, 1, (size_t)len - got, stdin);
		if (n == 0) {
			free(body);
			return NULL;
		}
		got += n;
	}
	body[got] = '\0';
	return body;
}

// ---------------------------------------------------------------------------
// list
// ---------------------------------------------------------------------------

//     GET list?path=<dir>[&hidden=1]
//         -> [{"path","name","ctime"[,"size"]}, ...]
//
// The shape the firmware's list.cgi returned. A folder's path ends in "/";
// ctime is the modification time, as a string, as it was there.
static int do_list(void) {
	const char *query = getenv("QUERY_STRING");
	if (!query) {
		query = "";
	}

	char path[MAX_PATH];
	if (!query_value(query, "path", path, sizeof(path)) || !path[0]) {
		return not_found("no path");
	}

	char hidden_flag[8] = "";
	bool hidden = query_value(query, "hidden", hidden_flag, sizeof(hidden_flag)) && hidden_flag[0] == '1';

	if (!clean_path(path, 0)) {
		return not_found("path not allowed");
	}

	DIR *dir = opendir(path);
	if (!dir) {
		return not_found("cannot open");
	}

	printf("Content-Type: application/json; charset=utf-8\r\n");
	printf("Cache-Control: no-store\r\n\r\n");
	putchar('[');

	struct dirent *entry;
	bool first = true;

	while ((entry = readdir(dir)) != NULL) {
		const char *name = entry->d_name;

		// "." and ".." are never entries anyone wants, hidden or not.
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
			continue;
		}
		if (!hidden && name[0] == '.') {
			continue;
		}

		// One byte is kept for the slash a folder gets below; a path that does
		// not fit is left out rather than listed under a cut name.
		char full[MAX_PATH + 256];
		int full_len = snprintf(full, sizeof(full), "%s/%s", path, name);
		if (full_len < 0 || (size_t)full_len + 1 >= sizeof(full)) {
			continue;
		}

		struct stat info;
		if (lstat(full, &info) != 0) {
			continue; // vanished between readdir and here; say nothing about it
		}

		bool is_dir = S_ISDIR(info.st_mode);

		if (!first) {
			putchar(',');
		}
		first = false;

		printf("{\"path\":");
		if (is_dir) {
			full[full_len] = '/';
			full[full_len + 1] = '\0';
		}
		print_json_string(full);
		printf(",\"name\":");
		print_json_string(name);
		printf(",\"ctime\":\"%ld\"", (long)info.st_mtime);

		if (!is_dir) {
			printf(",\"size\":%lld", (long long)info.st_size);
		}
		putchar('}');
	}

	putchar(']');
	putchar('\n');

	closedir(dir);
	return 0;
}

// ---------------------------------------------------------------------------
// create, move, delete
// ---------------------------------------------------------------------------

//     POST create   path=<new folder>          -> {"path"}
//
// One level, like mkdir without -p: the page makes a folder tree for an
// upload one level at a time, and ignores the answer when it already exists.
static int do_create(const char *form) {
	char path[MAX_PATH];
	if (!query_value(form, "path", path, sizeof(path)) || !clean_path(path, 2)) {
		return bad_request("invalid path");
	}
	if (exists(path)) {
		return conflict("path exists");
	}
	if (mkdir(path, 0777) != 0) {
		return server_error(strerror(errno));
	}
	return ok_path(path);
}

//     POST move     oldPath=<from>&newPath=<to>  -> {"path"}
//
// Rename and move are both this: a rename(). Never over something that is
// already there -- except the thing itself, which is what a change of case
// looks like on FAT, where "a.flac" and "A.flac" are one file.
static int do_move(const char *form) {
	char from[MAX_PATH], to[MAX_PATH];
	if (!query_value(form, "oldPath", from, sizeof(from)) || !clean_path(from, 2)) {
		return bad_request("invalid oldPath");
	}
	if (!query_value(form, "newPath", to, sizeof(to)) || !clean_path(to, 2)) {
		return bad_request("invalid newPath");
	}

	struct stat a, b;
	if (lstat(from, &a) != 0) {
		return not_found("oldPath does not exist");
	}
	if (lstat(to, &b) == 0 && !(a.st_dev == b.st_dev && a.st_ino == b.st_ino)) {
		return conflict("newPath exists");
	}
	if (rename(from, to) != 0) {
		// EXDEV (another card) and EINVAL (a folder into itself) included:
		// neither is something to paper over with a copy.
		return server_error(strerror(errno));
	}
	return ok_path(to);
}

static int remove_one(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
	(void)st;
	(void)ftw;
	int rc = (flag == FTW_DP) ? rmdir(path) : unlink(path);
	if (rc != 0) {
		fprintf(stderr, "delete: %s: %s\n", path, strerror(errno));
	}
	return rc; // stop at the first thing that will not go
}

//     POST delete   path=<file or folder>      -> {"path"}
//
// A folder goes with everything in it. Depth first, never following a link:
// a symlink is removed, not what it points at.
static int do_delete(const char *form) {
	char path[MAX_PATH];
	if (!query_value(form, "path", path, sizeof(path)) || !clean_path(path, 2)) {
		return bad_request("invalid path");
	}
	if (!exists(path)) {
		return not_found("path does not exist");
	}
	if (nftw(path, remove_one, 16, FTW_DEPTH | FTW_PHYS) != 0) {
		return server_error(strerror(errno));
	}
	return ok_path(path);
}

// ---------------------------------------------------------------------------
// download
// ---------------------------------------------------------------------------

// RFC 5987: what goes into filename*=UTF-8''..., everything but the
// unreserved characters percent-encoded.
static void print_attr_value(const char *s) {
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
			strchr("!#$&+-.^_`|~", *p)) {
			putchar(*p);
		} else {
			printf("%%%02X", *p);
		}
	}
}

//     GET download?path=<file>   -> the file, as an attachment
static int do_download(void) {
	const char *query = getenv("QUERY_STRING");
	char path[MAX_PATH];
	if (!query || !query_value(query, "path", path, sizeof(path)) || !clean_path(path, 2)) {
		return not_found("invalid path");
	}

	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		return not_found(strerror(errno));
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return not_found("not a file");
	}

	const char *name = strrchr(path, '/') + 1; // clean_path left at least one

	// A plain filename= for old clients, with anything that would end the
	// quoted string or the header swapped out; the exact name in filename*.
	printf("Content-Type: application/octet-stream\r\n");
	printf("Content-Length: %lld\r\n", (long long)st.st_size);
	printf("Cache-Control: no-store\r\n");
	printf("Content-Disposition: attachment; filename=\"");
	for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
		putchar((*p == '"' || *p == '\\' || *p < 0x20 || *p >= 0x80) ? '_' : *p);
	}
	printf("\"; filename*=UTF-8''");
	print_attr_value(name);
	printf("\r\n\r\n");
	fflush(stdout);

	static char buf[IO_CHUNK];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		// A browser that cancels closes the connection, and the write fails or
		// SIGPIPE ends this process: either way there is nobody left to tell.
		if (fwrite(buf, 1, (size_t)n, stdout) != (size_t)n) {
			break;
		}
	}
	close(fd);
	fflush(stdout);
	return 0;
}

// ---------------------------------------------------------------------------
// upload
//
//     POST upload   multipart/form-data: path=<folder>, then files[]=<file>
//                   -> {"path"} of the file written
//
// Streamed: a file can be bigger than the memory there is, so the body is
// read through a window and written as it comes. It goes to a hidden name in
// the target folder first, and is renamed onto the real one only once it has
// all arrived and been synced, so a cancelled or broken upload leaves nothing
// behind and never truncates a file that was already there.
// ---------------------------------------------------------------------------

struct body {
	char buf[IO_CHUNK + 256];
	size_t start, end;	// unread bytes are buf[start..end)
	long long left; // not yet read from stdin
};

// Moves what is left to the front and tops the window up. False when there is
// nothing more to come and nothing was added.
static bool body_fill(struct body *b) {
	if (b->start > 0) {
		memmove(b->buf, b->buf + b->start, b->end - b->start);
		b->end -= b->start;
		b->start = 0;
	}
	if (b->left <= 0 || b->end == sizeof(b->buf)) {
		return false;
	}
	size_t want = sizeof(b->buf) - b->end;
	if ((long long)want > b->left) {
		want = (size_t)b->left;
	}
	size_t n = fread(b->buf + b->end, 1, want, stdin);
	if (n == 0) {
		b->left = 0; // the browser went away
		return false;
	}
	b->end += n;
	b->left -= (long long)n;
	return true;
}

static char *find_bytes(char *hay, size_t hay_len, const char *needle, size_t needle_len) {
	if (needle_len == 0 || hay_len < needle_len) {
		return NULL;
	}
	for (size_t i = 0; i + needle_len <= hay_len; i++) {
		if (hay[i] == needle[0] && memcmp(hay + i, needle, needle_len) == 0) {
			return hay + i;
		}
	}
	return NULL;
}

// Reads one part's headers, up to and including the blank line, into `out`.
static bool read_part_headers(struct body *b, char *out, size_t size) {
	for (;;) {
		char *end = find_bytes(b->buf + b->start, b->end - b->start, "\r\n\r\n", 4);
		if (end) {
			size_t n = (size_t)(end - (b->buf + b->start));
			if (n >= size) {
				return false;
			}
			memcpy(out, b->buf + b->start, n);
			out[n] = '\0';
			b->start += n + 4;
			return true;
		}
		if (!body_fill(b)) {
			return false;
		}
	}
}

// Passes one part's content to `sink` (or drops it, if NULL) up to the
// delimiter, and steps over the delimiter. *last is set when it was the final
// one. False on a body that ends before the delimiter, or a sink that fails.
static bool read_part_body(struct body *b, const char *delim, size_t delim_len, FILE *sink, char *small,
						   size_t small_size, bool *last) {
	size_t small_len = 0;

	for (;;) {
		char *at = b->buf + b->start;
		size_t avail = b->end - b->start;
		char *hit = find_bytes(at, avail, delim, delim_len);

		// Everything before the delimiter, or before the point where one could
		// still be starting, is content.
		size_t take = hit ? (size_t)(hit - at) : (avail >= delim_len ? avail - (delim_len - 1) : 0);

		if (take > 0) {
			if (sink && fwrite(at, 1, take, sink) != take) {
				return false;
			}
			if (small) {
				size_t room = small_size - 1 - small_len;
				size_t n = take < room ? take : room;
				memcpy(small + small_len, at, n);
				small_len += n;
				small[small_len] = '\0';
			}
			b->start += take;
		}

		if (hit) {
			b->start += delim_len;
			// "--" after the boundary ends the body; CRLF starts another part.
			while (b->end - b->start < 2) {
				if (!body_fill(b)) {
					return false;
				}
			}
			*last = memcmp(b->buf + b->start, "--", 2) == 0;
			b->start += 2;
			return true;
		}

		if (!body_fill(b)) {
			return false;
		}
	}
}

// `name="..."` (or filename=) out of a Content-Disposition header. Browsers
// percent-encode a quote, CR and LF in these, and nothing else, so a quoted
// string here ends at the next quote.
static bool header_param(const char *headers, const char *param, char *out, size_t size) {
	char key[32];
	snprintf(key, sizeof(key), "%s=\"", param);

	for (const char *at = headers; (at = strstr(at, key)) != NULL; at++) {
		// "name=" must not match the end of "filename=".
		if (at > headers && at[-1] != ' ' && at[-1] != ';') {
			continue;
		}
		at += strlen(key);
		const char *quote = strchr(at, '"');
		if (!quote || (size_t)(quote - at) >= size) {
			return false;
		}
		memcpy(out, at, (size_t)(quote - at));
		out[quote - at] = '\0';
		return true;
	}
	return false;
}

static void percent_decode(char *s) {
	char *out = s;
	for (char *in = s; *in; in++) {
		if (*in == '%' && hexval(in[1]) >= 0 && hexval(in[2]) >= 0) {
			*out++ = (char)((hexval(in[1]) << 4) | hexval(in[2]));
			in += 2;
		} else {
			*out++ = *in;
		}
	}
	*out = '\0';
}

// The hidden file being written, for the signal handler to take away: thttpd
// ends a CGI with a signal when the browser goes or the time runs out.
static char g_part_path[MAX_PATH + 300];

static void upload_killed(int sig) {
	(void)sig;
	if (g_part_path[0]) {
		unlink(g_part_path);
	}
	_exit(1);
}

static int do_upload(void) {
	signal(SIGTERM, upload_killed);
	signal(SIGINT, upload_killed);
	signal(SIGHUP, upload_killed);
	signal(SIGPIPE, upload_killed);

	const char *type = getenv("CONTENT_TYPE");
	const char *method = getenv("REQUEST_METHOD");
	if (!method || strcmp(method, "POST") != 0 || !type || strncmp(type, "multipart/form-data", 19) != 0) {
		return bad_request("not a multipart POST");
	}

	// boundary=xyz or boundary="xyz"
	const char *bp = strstr(type, "boundary=");
	if (!bp) {
		return bad_request("no boundary");
	}
	bp += 9;
	char boundary[80];
	size_t blen = 0;
	bool quoted = *bp == '"';
	if (quoted) {
		bp++;
	}
	while (*bp && blen + 1 < sizeof(boundary) && (quoted ? *bp != '"' : (*bp != ';' && *bp != ' '))) {
		boundary[blen++] = *bp++;
	}
	boundary[blen] = '\0';
	if (blen == 0) {
		return bad_request("empty boundary");
	}

	static struct body b;
	b.left = content_length();
	if (b.left <= 0) {
		return bad_request("no body");
	}

	// Every delimiter is CRLF "--" boundary; the first one has no CRLF in
	// front of it, so one is put there and they all look alike.
	char delim[90];
	size_t delim_len = (size_t)snprintf(delim, sizeof(delim), "\r\n--%s", boundary);
	memcpy(b.buf, "\r\n", 2);
	b.start = 0;
	b.end = 2;

	// The preamble, which is nothing, up to the first delimiter.
	bool last = false;
	if (!read_part_body(&b, delim, delim_len, NULL, NULL, 0, &last) || last) {
		return bad_request("empty form");
	}

	char dir[MAX_PATH] = "";
	char written[MAX_PATH + 256] = "";

	while (!last) {
		char headers[2048];
		if (!read_part_headers(&b, headers, sizeof(headers))) {
			return bad_request("bad part headers");
		}

		char field[64], filename[256];
		if (!header_param(headers, "name", field, sizeof(field))) {
			return bad_request("part without a name");
		}

		if (!header_param(headers, "filename", filename, sizeof(filename))) {
			// An ordinary field. The only one that matters is the folder.
			char value[MAX_PATH];
			value[0] = '\0';
			if (!read_part_body(&b, delim, delim_len, NULL, value, sizeof(value), &last)) {
				return bad_request("truncated form");
			}
			if (strlen(value) >= sizeof(value) - 1) {
				return bad_request("field too long"); // cut short, it would be another path
			}
			if (strcmp(field, "path") == 0) {
				snprintf(dir, sizeof(dir), "%s", value);
				if (!clean_path(dir, 1)) {
					return bad_request("invalid path");
				}
				struct stat st;
				if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
					return not_found("path is not a folder");
				}
			}
			continue;
		}

		// A file. The page sends the folder first; without one there is
		// nowhere to put it.
		percent_decode(filename);
		if (!dir[0]) {
			return bad_request("file before path");
		}
		if (!clean_name(filename)) {
			return bad_request("invalid file name");
		}

		char final_path[MAX_PATH + 256], part_path[MAX_PATH + 300];
		if (snprintf(final_path, sizeof(final_path), "%s/%s", dir, filename) >= (int)sizeof(final_path) ||
			snprintf(part_path, sizeof(part_path), "%s/.%s.sonix-upload", dir, filename) >= (int)sizeof(part_path)) {
			return bad_request("name too long");
		}

		snprintf(g_part_path, sizeof(g_part_path), "%s", part_path);
		FILE *out = fopen(part_path, "wb");
		if (!out) {
			g_part_path[0] = '\0';
			return server_error(strerror(errno));
		}
		static char out_buf[IO_CHUNK];
		setvbuf(out, out_buf, _IOFBF, sizeof(out_buf));

		bool got = read_part_body(&b, delim, delim_len, out, NULL, 0, &last);
		bool flushed = fflush(out) == 0 && fsync(fileno(out)) == 0;
		fclose(out);

		if (!got || !flushed) {
			int err = errno;
			unlink(part_path);
			g_part_path[0] = '\0';
			return got ? server_error(strerror(err)) : bad_request("upload cut short");
		}
		int renamed = rename(part_path, final_path);
		int err = errno;
		if (renamed != 0) {
			unlink(part_path);
		}
		g_part_path[0] = '\0';
		if (renamed != 0) {
			return server_error(strerror(err));
		}
		snprintf(written, sizeof(written), "%s", final_path);
	}

	if (!written[0]) {
		return bad_request("no file");
	}
	return ok_path(written);
}

// ---------------------------------------------------------------------------

// The URLs the page asks for, and which one each is. "sonix-list" is the name
// the listing had while the firmware's own programs still answered the rest;
// a page cached from then still asks for it.
static const struct {
	const char *name;
	enum action action;
} names[] = {
	{"list", ACT_LIST},		{"sonix-list", ACT_LIST}, {"upload", ACT_UPLOAD}, {"download", ACT_DOWNLOAD},
	{"create", ACT_CREATE}, {"move", ACT_MOVE},		  {"delete", ACT_DELETE},
};

// Which request this is, from the name it was run under.
static bool pick_action(int argc, char **argv) {
	const char *name = (argc > 0 && argv[0]) ? argv[0] : "";
	const char *slash = strrchr(name, '/');
	if (slash) {
		name = slash + 1;
	}

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strcmp(name, names[i].name) == 0) {
			g_action = names[i].action;
			return true;
		}
	}
	return false;
}

int main(int argc, char **argv) {
	// Every web server sets this before running a CGI, and nothing else does;
	// and the name has to be one of the page's.
	if (getenv("GATEWAY_INTERFACE") == NULL || !pick_action(argc, argv)) {
		fprintf(stderr, "sonix_webcgi: run by thttpd for the Wi-Fi transfer page, as one of:");
		for (unsigned i = 0; webcgi_names[i]; i++) {
			fprintf(stderr, " %s", webcgi_names[i]);
		}
		fputc('\n', stderr);
		return 2;
	}

	if (g_action == ACT_LIST) {
		return do_list();
	}
	if (g_action == ACT_DOWNLOAD) {
		return do_download();
	}
	if (g_action == ACT_UPLOAD) {
		return do_upload();
	}

	char *form = read_form();
	if (!form) {
		return bad_request("no form");
	}

	int rc;
	switch (g_action) {
	case ACT_CREATE:
		rc = do_create(form);
		break;
	case ACT_MOVE:
		rc = do_move(form);
		break;
	case ACT_DELETE:
		rc = do_delete(form);
		break;
	default:
		rc = not_found("unknown action");
		break;
	}
	free(form);
	return rc;
}
