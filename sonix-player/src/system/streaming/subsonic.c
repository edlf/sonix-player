#define _GNU_SOURCE 1
#include "subsonic.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/system/core/config.h"
#include "src/system/core/json.h"
#include "src/system/core/lang.h"
#include "src/system/core/md5.h"
#include "src/system/core/utils.h"
#include "src/system/decode/growfile.h"
#include "src/system/net/http.h"
#include "src/system/streaming/streamturn.h"

#define SUBSONIC_API_VERSION "1.16.1"
#define SUBSONIC_CLIENT_NAME "Sonix"
#define SUBSONIC_TIMEOUT_SECS 15
#define SUBSONIC_BODY_LIMIT (2 * 1024 * 1024)
#define SUBSONIC_CACHE_DIR ".local/subsonic-cache"
#define FETCH_TIMEOUT_SECS 25
#define FETCH_CHUNK 32768

static char cfg_server[SUBSONIC_URL_MAX];
static char cfg_user[128];
static char cfg_password[128];
static bool cfg_remember;

static char cache_dir[512];

static __thread char last_error[256];
static __thread char cache_last_error[192];

const char *subsonic_last_error(void) { return last_error; }
const char *subsonic_cache_last_error(void) { return cache_last_error; }

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	vsnprintf(last_error, sizeof(last_error), fmt, args);
	va_end(args);
}
static void clear_error(void) { last_error[0] = '\0'; }
static void set_cache_error(const char *what) { snprintf(cache_last_error, sizeof(cache_last_error), "%s", what ? what : ""); }

static void copy_str(char *dst, size_t dst_size, const char *src) {
	if (!dst || dst_size == 0) return;
	if (!src) src = "";
	snprintf(dst, dst_size, "%s", src);
}

static void trim_spaces(char *s) {
	if (!s) return;
	char *start = s;
	while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') start++;
	char *end = start + strlen(start);
	while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
	size_t n = (size_t)(end - start);
	if (start != s) memmove(s, start, n);
	s[n] = '\0';
}

static void trim_slashes(char *s) {
	if (!s) return;
	size_t n = strlen(s);
	while (n > 0 && s[n - 1] == '/') {
		s[n - 1] = '\0';
		n--;
	}
}

static void normalize_server(char *s, size_t size) {
	if (!s || !s[0]) return;
	trim_spaces(s);
	trim_slashes(s);
	if (!s[0]) return;
	if (strncasecmp(s, "http://", 7) != 0 && strncasecmp(s, "https://", 8) != 0) {
		char tmp[SUBSONIC_URL_MAX];
		snprintf(tmp, sizeof(tmp), "http://%s", s);
		copy_str(s, size, tmp);
	}
	trim_slashes(s);
}

void subsonic_init(void) {
	copy_str(cfg_server, sizeof(cfg_server), config_get("subsonic", "server", ""));
	normalize_server(cfg_server, sizeof(cfg_server));
	copy_str(cfg_user, sizeof(cfg_user), config_get("subsonic", "user", ""));
	trim_spaces(cfg_user);
	copy_str(cfg_password, sizeof(cfg_password), config_get("subsonic", "password", ""));
	cfg_remember = (int)config_get_int("subsonic", "remember", 1) != 0;
	/* If remember is off, do not keep a persisted password in memory across restarts. */
	if (!cfg_remember) {
		cfg_password[0] = '\0';
	}
	printf("subsonic: %s\n", subsonic_configured() ? "configured" : "not configured");
}

bool subsonic_configured(void) { return cfg_server[0] && cfg_user[0] && cfg_password[0]; }
bool subsonic_logged_in(void) { return subsonic_configured(); }
const char *subsonic_server(void) { return cfg_server; }
const char *subsonic_username(void) { return cfg_user; }
const char *subsonic_password(void) { return cfg_password; }
bool subsonic_remember(void) { return cfg_remember; }

static void save_config(void) {
	config_set("subsonic", "server", cfg_server);
	config_set("subsonic", "user", cfg_user);
	config_set_int("subsonic", "remember", cfg_remember ? 1 : 0);
	config_set("subsonic", "password", cfg_remember ? cfg_password : "");
	config_save();
}

void subsonic_set_credentials(const char *server, const char *user, const char *password, bool remember) {
	copy_str(cfg_server, sizeof(cfg_server), server ? server : "");
	normalize_server(cfg_server, sizeof(cfg_server));
	copy_str(cfg_user, sizeof(cfg_user), user ? user : "");
	trim_spaces(cfg_user);
	copy_str(cfg_password, sizeof(cfg_password), password ? password : "");
	cfg_remember = remember;
	save_config();
}

void subsonic_logout(void) {
	cfg_password[0] = '\0';
	cfg_user[0] = '\0';
	/* Keep server for convenience? clear it too for a real logout. */
	cfg_server[0] = '\0';
	cfg_remember = false;
	config_set("subsonic", "server", "");
	config_set("subsonic", "user", "");
	config_set("subsonic", "password", "");
	config_set_int("subsonic", "remember", 0);
	config_save();
}

static void random_salt(char *out, size_t out_size) {
	unsigned char buf[8];
	bool got = false;
	FILE *f = fopen("/dev/urandom", "rb");
	if (f) {
		if (fread(buf, 1, sizeof(buf), f) == sizeof(buf)) got = true;
		fclose(f);
	}
	if (!got) {
		unsigned long v = (unsigned long)time(NULL) ^ (unsigned long)getpid() ^ (unsigned long)rand();
		for (size_t i = 0; i < sizeof(buf); i++) {
			v = v * 1664525ul + 1013904223ul + (unsigned long)i;
			buf[i] = (unsigned char)(v >> 16);
		}
	}
	static const char HEX[] = "0123456789abcdef";
	size_t n = (out_size - 1) / 2;
	if (n > sizeof(buf)) n = sizeof(buf);
	for (size_t i = 0; i < n; i++) {
		out[i * 2] = HEX[(buf[i] >> 4) & 0xF];
		out[i * 2 + 1] = HEX[buf[i] & 0xF];
	}
	out[n * 2] = '\0';
}

static bool append_param(char *url, size_t url_size, const char *key, const char *value, bool first) {
	char enc[512];
	http_url_encode(value ? value : "", enc, sizeof(enc));
	size_t len = strlen(url);
	int n = snprintf(url + len, url_size - len, "%s%s=%s", first ? "?" : "&", key, enc);
	return n > 0 && (size_t)n < (url_size - len);
}

/* Builds base URL with auth params. extra may be NULL or "k=v&k2=v2" (already raw/encoded as needed). */
static bool build_url(char *out, size_t out_size, const char *method, const char *extra_kv) {
	if (!subsonic_configured()) {
		set_error("%s", tr("subsonic_not_configured"));
		return false;
	}
	char salt[32];
	random_salt(salt, sizeof(salt));

	char token_src[320];
	snprintf(token_src, sizeof(token_src), "%s%s", cfg_password, salt);
	char token[MD5_HEX_LEN];
	md5_hex(token_src, strlen(token_src), token);

	int n = snprintf(out, out_size, "%s/rest/%s.view", cfg_server, method);
	if (n <= 0 || (size_t)n >= out_size) {
		set_error("%s", tr("subsonic_bad_url"));
		return false;
	}
	if (!append_param(out, out_size, "u", cfg_user, true)) return false;
	if (!append_param(out, out_size, "t", token, false)) return false;
	if (!append_param(out, out_size, "s", salt, false)) return false;
	if (!append_param(out, out_size, "v", SUBSONIC_API_VERSION, false)) return false;
	if (!append_param(out, out_size, "c", SUBSONIC_CLIENT_NAME, false)) return false;
	if (!append_param(out, out_size, "f", "json", false)) return false;

	if (extra_kv && extra_kv[0]) {
		size_t len = strlen(out);
		n = snprintf(out + len, out_size - len, "&%s", extra_kv);
		if (n <= 0 || (size_t)n >= (out_size - len)) return false;
	}
	return true;
}

static bool parse_response(const char *body, json_doc_t *doc, int *resp_out) {
	if (!json_parse(body, doc)) {
		set_error("%s", tr("subsonic_bad_response"));
		return false;
	}
	int root = json_root(doc);
	int resp = json_get(doc, root, "subsonic-response");
	if (resp < 0) {
		/* some servers might use different casing? unlikely */
		set_error("%s", tr("subsonic_bad_response"));
		json_free(doc);
		return false;
	}
	char status[16] = "";
	json_obj_str(doc, resp, "status", status, sizeof(status));
	if (strcmp(status, "ok") != 0) {
		int err = json_get(doc, resp, "error");
		char msg[200] = "";
		if (err >= 0) json_obj_str(doc, err, "message", msg, sizeof(msg));
		if (!msg[0]) snprintf(msg, sizeof(msg), "%s", tr("subsonic_request_failed"));
		set_error("%s", msg);
		json_free(doc);
		return false;
	}
	*resp_out = resp;
	return true;
}

static bool api_get_json(const char *method, const char *extra_kv, char **body_out, json_doc_t *doc, int *resp_out) {
	clear_error();
	*body_out = NULL;
	char url[2048];
	if (!build_url(url, sizeof(url), method, extra_kv)) return false;

	int status = 0;
	size_t len = 0;
	char *body = NULL;
	if (!http_get_ex(url, NULL, true, &body, &len, SUBSONIC_BODY_LIMIT, SUBSONIC_TIMEOUT_SECS, &status)) {
		const char *why = http_last_error();
		set_error("%s", (why && why[0]) ? why : tr("subsonic_no_reply"));
		return false;
	}
	/* Even on non-200 Subsonic may return JSON error; try to parse. */
	(void)status;
	(void)len;
	int resp = -1;
	if (!parse_response(body, doc, &resp)) {
		free(body);
		return false;
	}
	*body_out = body;
	*resp_out = resp;
	return true;
}

bool subsonic_ping(void) {
	char *body = NULL;
	json_doc_t doc;
	int resp = -1;
	if (!api_get_json("ping", NULL, &body, &doc, &resp)) return false;
	json_free(&doc);
	free(body);
	clear_error();
	return true;
}

static bool tok_is_array(const json_doc_t *doc, int i) { return doc && i >= 0 && i < doc->count && doc->toks[i].type == JSON_ARRAY; }
static bool tok_is_object(const json_doc_t *doc, int i) { return doc && i >= 0 && i < doc->count && doc->toks[i].type == JSON_OBJECT; }

static void json_copy_str(const json_doc_t *doc, int obj, const char *key, char *out, size_t out_size) {
	if (!out || out_size == 0) return;
	out[0] = '\0';
	if (!doc || obj < 0) return;
	if (json_obj_str(doc, obj, key, out, out_size)) return;
	/* Some fields may be numbers (id). */
	long v = json_obj_long(doc, obj, key, LONG_MIN);
	if (v != LONG_MIN) snprintf(out, out_size, "%ld", v);
}

static int json_get_int(const json_doc_t *doc, int obj, const char *key) {
	if (!doc || obj < 0) return 0;
	return (int)json_obj_long(doc, obj, key, 0);
}

static bool make_extra(char *out, size_t out_size, const char *k1, const char *v1, const char *k2, const char *v2,
					   const char *k3, const char *v3) {
	out[0] = '\0';
	size_t used = 0;
	const char *keys[3] = {k1, k2, k3};
	const char *vals[3] = {v1, v2, v3};
	for (int i = 0; i < 3; i++) {
		if (!keys[i] || !vals[i]) continue;
		char enc[512];
		http_url_encode(vals[i], enc, sizeof(enc));
		int n = snprintf(out + used, out_size - used, "%s%s=%s", (used ? "&" : ""), keys[i], enc);
		if (n <= 0 || (size_t)n >= out_size - used) return false;
		used += (size_t)n;
	}
	return true;
}

int subsonic_get_artists(subsonic_artist_t *out, int max) {
	if (!out || max <= 0) return 0;
	char *body = NULL; json_doc_t doc; int resp = -1;
	if (!api_get_json("getArtists", NULL, &body, &doc, &resp)) return -1;
	int artists = json_get(&doc, resp, "artists");
	int index_arr = (artists >= 0) ? json_get(&doc, artists, "index") : -1;
	int count = 0;
	if (index_arr >= 0 && tok_is_array(&doc, index_arr)) {
		int nidx = json_len(&doc, index_arr);
		for (int i = 0; i < nidx && count < max; i++) {
			int idx = json_at(&doc, index_arr, i);
			int arr = json_get(&doc, idx, "artist");
			if (arr < 0 || !tok_is_array(&doc, arr)) continue;
			int na = json_len(&doc, arr);
			for (int j = 0; j < na && count < max; j++) {
				int a = json_at(&doc, arr, j);
				if (a < 0) continue;
				subsonic_artist_t *dst = &out[count];
				memset(dst, 0, sizeof(*dst));
				json_copy_str(&doc, a, "id", dst->id, sizeof(dst->id));
				json_copy_str(&doc, a, "name", dst->name, sizeof(dst->name));
				dst->album_count = json_get_int(&doc, a, "albumCount");
				if (dst->id[0] && dst->name[0]) count++;
			}
		}
	}
	/* Some servers return artists.index as object? handle single object. */
	if (count == 0 && index_arr >= 0 && tok_is_object(&doc, index_arr)) {
		int arr = json_get(&doc, index_arr, "artist");
		if (arr >= 0 && tok_is_array(&doc, arr)) {
			int na = json_len(&doc, arr);
			for (int j = 0; j < na && count < max; j++) {
				int a = json_at(&doc, arr, j);
				if (a < 0) continue;
				subsonic_artist_t *dst = &out[count];
				memset(dst, 0, sizeof(*dst));
				json_copy_str(&doc, a, "id", dst->id, sizeof(dst->id));
				json_copy_str(&doc, a, "name", dst->name, sizeof(dst->name));
				dst->album_count = json_get_int(&doc, a, "albumCount");
				if (dst->id[0] && dst->name[0]) count++;
			}
		}
	}
	json_free(&doc);
	free(body);
	return count;
}

static void parse_album_obj(const json_doc_t *doc, int a, subsonic_album_t *dst) {
	memset(dst, 0, sizeof(*dst));
	json_copy_str(doc, a, "id", dst->id, sizeof(dst->id));
	json_copy_str(doc, a, "name", dst->name, sizeof(dst->name));
	if (!dst->name[0]) json_copy_str(doc, a, "title", dst->name, sizeof(dst->name));
	json_copy_str(doc, a, "artist", dst->artist, sizeof(dst->artist));
	json_copy_str(doc, a, "coverArt", dst->cover_id, sizeof(dst->cover_id));
	dst->song_count = json_get_int(doc, a, "songCount");
	if (dst->song_count == 0) dst->song_count = json_get_int(doc, a, "childCount");
	dst->year = json_get_int(doc, a, "year");
}

static void parse_song_obj(const json_doc_t *doc, int s, subsonic_song_t *dst) {
	memset(dst, 0, sizeof(*dst));
	json_copy_str(doc, s, "id", dst->id, sizeof(dst->id));
	json_copy_str(doc, s, "title", dst->title, sizeof(dst->title));
	json_copy_str(doc, s, "artist", dst->artist, sizeof(dst->artist));
	json_copy_str(doc, s, "album", dst->album, sizeof(dst->album));
	json_copy_str(doc, s, "albumId", dst->album_id, sizeof(dst->album_id));
	json_copy_str(doc, s, "coverArt", dst->cover_id, sizeof(dst->cover_id));
	json_copy_str(doc, s, "suffix", dst->suffix, sizeof(dst->suffix));
	dst->duration = json_get_int(doc, s, "duration");
	dst->track = json_get_int(doc, s, "track");
}

int subsonic_get_artist_albums(const char *artist_id, subsonic_album_t *out, int max) {
	if (!out || max <= 0 || !artist_id || !artist_id[0]) return 0;
	char extra[256];
	if (!make_extra(extra, sizeof(extra), "id", artist_id, NULL, NULL, NULL, NULL)) return -1;
	char *body = NULL; json_doc_t doc; int resp = -1;
	if (!api_get_json("getArtist", extra, &body, &doc, &resp)) return -1;
	int artist = json_get(&doc, resp, "artist");
	int arr = (artist >= 0) ? json_get(&doc, artist, "album") : -1;
	int count = 0;
	if (arr >= 0 && tok_is_array(&doc, arr)) {
		int n = json_len(&doc, arr);
		for (int i = 0; i < n && count < max; i++) {
			int a = json_at(&doc, arr, i);
			if (a < 0) continue;
			parse_album_obj(&doc, a, &out[count]);
			if (out[count].id[0]) count++;
		}
	} else if (arr >= 0 && tok_is_object(&doc, arr)) {
		parse_album_obj(&doc, arr, &out[count]);
		if (out[count].id[0]) count++;
	}
	json_free(&doc);
	free(body);
	return count;
}

int subsonic_get_album_songs(const char *album_id, subsonic_song_t *out, int max) {
	if (!out || max <= 0 || !album_id || !album_id[0]) return 0;
	char extra[256];
	if (!make_extra(extra, sizeof(extra), "id", album_id, NULL, NULL, NULL, NULL)) return -1;
	char *body = NULL; json_doc_t doc; int resp = -1;
	if (!api_get_json("getAlbum", extra, &body, &doc, &resp)) return -1;
	int album = json_get(&doc, resp, "album");
	int arr = (album >= 0) ? json_get(&doc, album, "song") : -1;
	int count = 0;
	if (arr >= 0 && tok_is_array(&doc, arr)) {
		int n = json_len(&doc, arr);
		for (int i = 0; i < n && count < max; i++) {
			int s = json_at(&doc, arr, i);
			if (s < 0) continue;
			parse_song_obj(&doc, s, &out[count]);
			if (out[count].id[0]) count++;
		}
	} else if (arr >= 0 && tok_is_object(&doc, arr)) {
		parse_song_obj(&doc, arr, &out[count]);
		if (out[count].id[0]) count++;
	}
	json_free(&doc);
	free(body);
	return count;
}

int subsonic_get_album_list(subsonic_album_t *out, int max) {
	if (!out || max <= 0) return 0;
	char extra[256];
	char sizebuf[16];
	snprintf(sizebuf, sizeof(sizebuf), "%d", max);
	if (!make_extra(extra, sizeof(extra), "type", "alphabeticalByName", "size", sizebuf, NULL, NULL)) return -1;
	char *body = NULL; json_doc_t doc; int resp = -1;
	if (!api_get_json("getAlbumList2", extra, &body, &doc, &resp)) return -1;
	int list = json_get(&doc, resp, "albumList2");
	int arr = (list >= 0) ? json_get(&doc, list, "album") : -1;
	int count = 0;
	if (arr >= 0 && tok_is_array(&doc, arr)) {
		int n = json_len(&doc, arr);
		for (int i = 0; i < n && count < max; i++) {
			int a = json_at(&doc, arr, i);
			if (a < 0) continue;
			parse_album_obj(&doc, a, &out[count]);
			if (out[count].id[0]) count++;
		}
	} else if (arr >= 0 && tok_is_object(&doc, arr)) {
		parse_album_obj(&doc, arr, &out[count]);
		if (out[count].id[0]) count++;
	}
	json_free(&doc);
	free(body);
	return count;
}

int subsonic_search(const char *query, subsonic_song_t *songs, int max_songs, subsonic_album_t *albums, int max_albums,
					subsonic_artist_t *artists, int max_artists, int *song_count, int *album_count, int *artist_count) {
	if (song_count) *song_count = 0;
	if (album_count) *album_count = 0;
	if (artist_count) *artist_count = 0;
	if (!query || !query[0]) return 0;
	char sc[16], ac[16], arc[16];
	snprintf(sc, sizeof(sc), "%d", max_songs > 0 ? max_songs : 20);
	snprintf(ac, sizeof(ac), "%d", max_albums > 0 ? max_albums : 20);
	snprintf(arc, sizeof(arc), "%d", max_artists > 0 ? max_artists : 20);
	/* build extra manually: query + songCount + albumCount + artistCount */
	char extra[1024];
	char eq[512], es[32], ea[32], ear[32];
	http_url_encode(query, eq, sizeof(eq));
	http_url_encode(sc, es, sizeof(es));
	http_url_encode(ac, ea, sizeof(ea));
	http_url_encode(arc, ear, sizeof(ear));
	snprintf(extra, sizeof(extra), "query=%s&songCount=%s&albumCount=%s&artistCount=%s", eq, es, ea, ear);

	char *body = NULL; json_doc_t doc; int resp = -1;
	if (!api_get_json("search3", extra, &body, &doc, &resp)) return -1;
	int sr = json_get(&doc, resp, "searchResult3");
	if (sr < 0) sr = json_get(&doc, resp, "searchResult2"); /* fallback */
	int ns = 0, na = 0, nar = 0;
	if (sr >= 0) {
		int sarr = json_get(&doc, sr, "song");
		if (sarr >= 0 && tok_is_array(&doc, sarr) && songs && max_songs > 0) {
			int n = json_len(&doc, sarr);
			for (int i = 0; i < n && ns < max_songs; i++) { int it = json_at(&doc, sarr, i); if (it>=0){ parse_song_obj(&doc,it,&songs[ns]); if (songs[ns].id[0]) ns++; } }
		}
		int aarr = json_get(&doc, sr, "album");
		if (aarr >= 0 && tok_is_array(&doc, aarr) && albums && max_albums > 0) {
			int n = json_len(&doc, aarr);
			for (int i = 0; i < n && na < max_albums; i++) { int it = json_at(&doc, aarr, i); if (it>=0){ parse_album_obj(&doc,it,&albums[na]); if (albums[na].id[0]) na++; } }
		}
		int ararr = json_get(&doc, sr, "artist");
		if (ararr >= 0 && tok_is_array(&doc, ararr) && artists && max_artists > 0) {
			int n = json_len(&doc, ararr);
			for (int i = 0; i < n && nar < max_artists; i++) {
				int it = json_at(&doc, ararr, i); if (it < 0) continue;
				memset(&artists[nar], 0, sizeof(artists[nar]));
				json_copy_str(&doc, it, "id", artists[nar].id, sizeof(artists[nar].id));
				json_copy_str(&doc, it, "name", artists[nar].name, sizeof(artists[nar].name));
				artists[nar].album_count = json_get_int(&doc, it, "albumCount");
				if (artists[nar].id[0]) nar++;
			}
		}
	}
	json_free(&doc);
	free(body);
	if (song_count) *song_count = ns;
	if (album_count) *album_count = na;
	if (artist_count) *artist_count = nar;
	return ns + na + nar;
}

bool subsonic_stream_url(const char *song_id, char *out, size_t out_size) {
	if (!out || out_size == 0) return false;
	out[0] = '\0';
	if (!song_id || !song_id[0]) { set_error("%s", tr("subsonic_missing_id")); return false; }
	if (!subsonic_configured()) { set_error("%s", tr("subsonic_not_configured")); return false; }

	char salt[32];
	random_salt(salt, sizeof(salt));
	char token_src[320];
	snprintf(token_src, sizeof(token_src), "%s%s", cfg_password, salt);
	char token[MD5_HEX_LEN];
	md5_hex(token_src, strlen(token_src), token);

	char idenc[256], uenc[256];
	http_url_encode(song_id, idenc, sizeof(idenc));
	http_url_encode(cfg_user, uenc, sizeof(uenc));
	int n = snprintf(out, out_size,
					 "%s/rest/stream.view?id=%s&u=%s&t=%s&s=%s&v=%s&c=%s",
					 cfg_server, idenc, uenc, token, salt, SUBSONIC_API_VERSION, SUBSONIC_CLIENT_NAME);
	if (n <= 0 || (size_t)n >= out_size) {
		out[0] = '\0';
		set_error("%s", tr("subsonic_bad_url"));
		return false;
	}
	return true;
}

bool subsonic_cover_url(const char *cover_id, int size_px, char *out, size_t out_size) {
	if (!out || out_size == 0) return false;
	out[0] = '\0';
	if (!cover_id || !cover_id[0]) return false;
	if (!subsonic_configured()) return false;

	char salt[32];
	random_salt(salt, sizeof(salt));
	char token_src[320];
	snprintf(token_src, sizeof(token_src), "%s%s", cfg_password, salt);
	char token[MD5_HEX_LEN];
	md5_hex(token_src, strlen(token_src), token);

	char idenc[256], uenc[256];
	http_url_encode(cover_id, idenc, sizeof(idenc));
	http_url_encode(cfg_user, uenc, sizeof(uenc));
	int n = snprintf(out, out_size,
					 "%s/rest/getCoverArt.view?id=%s&u=%s&t=%s&s=%s&v=%s&c=%s",
					 cfg_server, idenc, uenc, token, salt, SUBSONIC_API_VERSION, SUBSONIC_CLIENT_NAME);
	if (n <= 0 || (size_t)n >= out_size) { out[0] = '\0'; return false; }
	if (size_px > 0) {
		size_t len = strlen(out);
		snprintf(out + len, out_size - len, "&size=%d", size_px);
	}
	return true;
}

/* -------------------------------------------------------------------------- */
/* Minimal download cache                                                     */
/* -------------------------------------------------------------------------- */

static pthread_mutex_t active_lock = PTHREAD_MUTEX_INITIALIZER;
static http_stream_t *active_stream;
static char active_id[SUBSONIC_ID_MAX];
static pthread_mutex_t gen_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned generation;
static bool abandon_registered;

static unsigned current_generation(void) {
	pthread_mutex_lock(&gen_lock);
	unsigned v = generation;
	pthread_mutex_unlock(&gen_lock);
	return v;
}

void subsonic_cache_abandon_all(void) {
	pthread_mutex_lock(&gen_lock);
	generation++;
	pthread_mutex_unlock(&gen_lock);
	pthread_mutex_lock(&active_lock);
	if (active_stream) http_stream_wake(active_stream);
	pthread_mutex_unlock(&active_lock);
}

static void register_abandon_once(void) {
	if (abandon_registered) return;
	abandon_registered = true;
	streamturn_register_abandon(subsonic_cache_abandon_all);
}

void subsonic_cache_set_root(const char *sd_root) {
	register_abandon_once();
	if (!sd_root || !*sd_root) { cache_dir[0] = '\0'; return; }
	snprintf(cache_dir, sizeof(cache_dir), "%s/%s", sd_root, SUBSONIC_CACHE_DIR);
}

bool subsonic_cache_ready(void) { return cache_dir[0] != '\0'; }

static void safe_name(const char *in, char *out, size_t out_size) {
	size_t o = 0;
	for (size_t i = 0; in && in[i] && o + 1 < out_size; i++) {
		unsigned char c = (unsigned char)in[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
			out[o++] = (char)c;
		else
			out[o++] = '_';
	}
	if (o == 0 && out_size > 1) out[o++] = '_';
	out[o] = '\0';
}

static const char *ext_for_suffix(const char *suffix) {
	if (!suffix || !suffix[0]) return "bin";
	if (strcasecmp(suffix, "mp3") == 0) return "mp3";
	if (strcasecmp(suffix, "flac") == 0) return "flac";
	if (strcasecmp(suffix, "ogg") == 0) return "ogg";
	if (strcasecmp(suffix, "opus") == 0) return "opus";
	if (strcasecmp(suffix, "m4a") == 0) return "m4a";
	if (strcasecmp(suffix, "aac") == 0) return "aac";
	if (strcasecmp(suffix, "wav") == 0) return "wav";
	return "bin";
}

void subsonic_cache_path(const char *song_id, const char *suffix, char *out, size_t size) {
	if (!out || size == 0) return;
	out[0] = '\0';
	if (!subsonic_cache_ready() || !song_id || !song_id[0]) return;
	char safe[SUBSONIC_ID_MAX];
	safe_name(song_id, safe, sizeof(safe));
	snprintf(out, size, "%.400s/%s.%s", cache_dir, safe, ext_for_suffix(suffix));
}

static void marker_path(const char *path, char *out, size_t size) {
	snprintf(out, size, "%.500s.part", path);
}

static bool ensure_dir(void) {
	if (!cache_dir[0]) return false;
	struct stat st;
	if (stat(cache_dir, &st) == 0) return S_ISDIR(st.st_mode);
	if (mkdir(cache_dir, 0775) == 0) return true;
	/* try parent then dir */
	char parent[512];
	snprintf(parent, sizeof(parent), "%s", cache_dir);
	char *slash = strrchr(parent, '/');
	if (slash) {
		*slash = '\0';
		mkdir(parent, 0775);
	}
	if (mkdir(cache_dir, 0775) == 0) return true;
	fprintf(stderr, "subsonic: cannot create cache dir '%s': %s\n", cache_dir, strerror(errno));
	return false;
}

bool subsonic_cache_has(const char *song_id, const char *suffix, char *out, size_t size) {
	char path[512];
	subsonic_cache_path(song_id, suffix, path, sizeof(path));
	if (!path[0]) return false;
	char marker[544]; marker_path(path, marker, sizeof(marker));
	struct stat st;
	if (stat(marker, &st) == 0) return false;
	if (stat(path, &st) != 0 || st.st_size == 0) return false;
	if (out && size) snprintf(out, size, "%s", path);
	return true;
}

bool subsonic_cache_owns(const char *path) {
	if (!path || !cache_dir[0]) return false;
	return strncmp(path, cache_dir, strlen(cache_dir)) == 0;
}

typedef struct {
	http_stream_t stream;
	FILE *f;
	char path[512];
	char marker[544];
	char id[SUBSONIC_ID_MAX];
	long done;
	long total;
	unsigned gen;
} dl_t;

static void clear_active(const char *id) {
	pthread_mutex_lock(&active_lock);
	if (id && active_id[0] && strcmp(active_id, id) == 0) active_id[0] = '\0';
	pthread_mutex_unlock(&active_lock);
}

static void download_end(dl_t *d, bool ok) {
	pthread_mutex_lock(&active_lock);
	if (active_stream == &d->stream) active_stream = NULL;
	if (d->id[0] && strcmp(active_id, d->id) == 0) active_id[0] = '\0';
	pthread_mutex_unlock(&active_lock);

	if (d->f) {
		if (fclose(d->f) != 0) ok = false;
		d->f = NULL;
	}
	http_stream_close(&d->stream);
	if (ok && d->total > 0 && d->done != d->total) ok = false;
	if (ok && d->done == 0) ok = false;
	growfile_finish(d->path, ok);
	if (ok) {
		remove(d->marker);
	} else {
		/* keep marker so incomplete file is not reused */
	}
	streamturn_release();
	free(d);
}

static bool download_pump(dl_t *d, long until, bool *finished) {
	char buf[FETCH_CHUNK];
	*finished = false;
	while (d->done < until || until == 0) {
		if (current_generation() != d->gen) return false;
		int n = http_stream_read(&d->stream, buf, (int)sizeof(buf));
		if (n < 0) return false;
		if (n == 0) { *finished = true; return true; }
		if (fwrite(buf, 1, (size_t)n, d->f) != (size_t)n) {
			set_cache_error(tr("download_failed"));
			return false;
		}
		fflush(d->f);
		d->done += n;
		growfile_progress(d->path, d->done);
	}
	return true;
}

static void *download_thread(void *arg) {
	dl_t *d = (dl_t *)arg;
	bool finished = false;
	bool ok = download_pump(d, 0, &finished);
	download_end(d, ok && finished);
	return NULL;
}

bool subsonic_cache_start(const char *song_id, const char *url, const char *suffix, int duration_secs, char *out,
						  size_t size) {
	(void)duration_secs;
	if (!out || size == 0) return false;
	out[0] = '\0';
	set_cache_error("");
	if (!subsonic_cache_ready()) { set_cache_error(tr("download_no_card")); return false; }
	if (!song_id || !song_id[0] || !url || !url[0]) { set_cache_error(tr("subsonic_bad_url")); return false; }

	if (subsonic_cache_has(song_id, suffix, out, size)) return true;
	if (!ensure_dir()) { set_cache_error(tr("cache_folder_failed")); return false; }

	char path[512];
	subsonic_cache_path(song_id, suffix, path, sizeof(path));
	if (!path[0]) { set_cache_error(tr("cache_folder_failed")); return false; }

	/* if already growing, just wait for it to become ready by returning path */
	if (growfile_is_growing(path)) {
		snprintf(out, size, "%s", path);
		return true;
	}

	/* Take turn (blocks) - but abandon others first so we don't deadlock behind them. */
	subsonic_cache_abandon_all();
	streamturn_acquire();

	dl_t *d = (dl_t *)calloc(1, sizeof(*d));
	if (!d) { streamturn_release(); set_cache_error(tr("download_failed")); return false; }
	snprintf(d->path, sizeof(d->path), "%s", path);
	snprintf(d->id, sizeof(d->id), "%s", song_id);
	marker_path(d->path, d->marker, sizeof(d->marker));
	d->gen = current_generation();

	pthread_mutex_lock(&active_lock);
	active_stream = &d->stream;
	snprintf(active_id, sizeof(active_id), "%s", song_id);
	pthread_mutex_unlock(&active_lock);

	if (!http_stream_open(&d->stream, url, FETCH_TIMEOUT_SECS)) {
		clear_active(song_id);
		pthread_mutex_lock(&active_lock); if (active_stream == &d->stream) active_stream = NULL; pthread_mutex_unlock(&active_lock);
		streamturn_release();
		free(d);
		set_cache_error(tr("subsonic_no_reply"));
		return false;
	}

	d->total = d->stream.content_length;
	d->f = fopen(d->path, "wb");
	if (!d->f) {
		clear_active(song_id);
		pthread_mutex_lock(&active_lock); if (active_stream == &d->stream) active_stream = NULL; pthread_mutex_unlock(&active_lock);
		http_stream_close(&d->stream);
		streamturn_release();
		free(d);
		set_cache_error(tr("download_failed"));
		return false;
	}
	/* create marker */
	FILE *mf = fopen(d->marker, "wb");
	if (mf) fclose(mf);

	growfile_announce(d->path, d->total);

	/* Prebuffer */
	long want = STREAM_PREBUFFER;
	if (d->total > 0 && d->total < want) want = d->total;
	if (want <= 0) want = STREAM_PREBUFFER;

	bool finished = false;
	bool ok = download_pump(d, want, &finished);
	if (!ok) {
		download_end(d, false);
		set_cache_error(tr("download_failed"));
		return false;
	}

	snprintf(out, size, "%s", d->path);

	if (finished) {
		/* small file fully downloaded */
		download_end(d, true);
		return true;
	}

	/* continue in background */
	pthread_t t;
	if (pthread_create(&t, NULL, download_thread, d) == 0) {
		pthread_detach(t);
	} else {
		/* couldn't spawn thread; finish synchronously by pumping rest */
		bool fin2 = false;
		bool ok2 = download_pump(d, 0, &fin2);
		download_end(d, ok2 && fin2);
		return ok2 && fin2;
	}
	return true;
}
