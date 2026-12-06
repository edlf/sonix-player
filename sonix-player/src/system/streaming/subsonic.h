#ifndef SUBSONIC_H
#define SUBSONIC_H

#include <stdbool.h>
#include <stddef.h>

// Subsonic / Navidrome streaming client.
//
// Talks directly to a Subsonic-compatible server (Subsonic API v1.16.1).
// Network calls block: call them from a worker thread, never from the GUI
// thread (same rule as qobuz.h / radio.c).
//
// Authentication uses the token scheme per request:
//   t = md5(password + salt), s = random salt, u = username, v=1.16.1, c=Sonix

#define SUBSONIC_ID_MAX 96
#define SUBSONIC_NAME_MAX 160
#define SUBSONIC_URL_MAX 512

typedef struct {
	char id[SUBSONIC_ID_MAX];
	char title[SUBSONIC_NAME_MAX];
	char artist[SUBSONIC_NAME_MAX];
	char album[SUBSONIC_NAME_MAX];
	char album_id[SUBSONIC_ID_MAX];
	char cover_id[SUBSONIC_ID_MAX];
	char suffix[16];
	int duration; // seconds
	int track;
} subsonic_song_t;

typedef struct {
	char id[SUBSONIC_ID_MAX];
	char name[SUBSONIC_NAME_MAX];
	char artist[SUBSONIC_NAME_MAX];
	char cover_id[SUBSONIC_ID_MAX];
	int song_count;
	int year;
} subsonic_album_t;

typedef struct {
	char id[SUBSONIC_ID_MAX];
	char name[SUBSONIC_NAME_MAX];
	int album_count;
} subsonic_artist_t;

// ---------------------------------------------------------------------------
// Config / session
// ---------------------------------------------------------------------------

void subsonic_init(void);
bool subsonic_configured(void); // server + user + password present
bool subsonic_logged_in(void);   // same as configured for Subsonic

const char *subsonic_server(void);
const char *subsonic_username(void);
const char *subsonic_password(void);
bool subsonic_remember(void);

void subsonic_set_credentials(const char *server, const char *user, const char *password, bool remember);
void subsonic_logout(void);

const char *subsonic_last_error(void);

// ---------------------------------------------------------------------------
// API (all block, return count or -1 on error; true/false for ping/url)
// ---------------------------------------------------------------------------

bool subsonic_ping(void);

int subsonic_get_artists(subsonic_artist_t *out, int max);
int subsonic_get_artist_albums(const char *artist_id, subsonic_album_t *out, int max);
int subsonic_get_album_songs(const char *album_id, subsonic_song_t *out, int max);
int subsonic_get_album_list(subsonic_album_t *out, int max);
int subsonic_search(const char *query, subsonic_song_t *songs, int max_songs, subsonic_album_t *albums, int max_albums,
					subsonic_artist_t *artists, int max_artists, int *song_count, int *album_count, int *artist_count);

// Builds a stream URL (no network). Returns false on bad args/config.
bool subsonic_stream_url(const char *song_id, char *out, size_t out_size);

// Builds a cover art URL (no network). `size` is pixels (0 = server default).
bool subsonic_cover_url(const char *cover_id, int size, char *out, size_t out_size);

// ---------------------------------------------------------------------------
// Playback cache (minimal, like qobuzcache but small)
//
// Downloads to <sd>/.local/subsonic-cache/ and returns once enough is buffered
// for the decoder to start. The rest continues in background.
// ---------------------------------------------------------------------------

void subsonic_cache_set_root(const char *sd_root);
bool subsonic_cache_ready(void);
void subsonic_cache_abandon_all(void);

// Path for a song id+suffix (no existence check).
void subsonic_cache_path(const char *song_id, const char *suffix, char *out, size_t size);

// True if fully downloaded.
bool subsonic_cache_has(const char *song_id, const char *suffix, char *out, size_t size);

// Start/download a song to cache. Blocks until prebuffer ready or failure.
// Call from worker thread.
bool subsonic_cache_start(const char *song_id, const char *url, const char *suffix, int duration_secs, char *out,
						  size_t size);

const char *subsonic_cache_last_error(void);

// True if path is inside subsonic cache.
bool subsonic_cache_owns(const char *path);

#endif /* SUBSONIC_H */
