/* output_sonix.c - gmrender output that hands the track to Sonix Player
 *
 * The renderer does not play anything itself. It passes each URL to the
 * player, which downloads, decodes and plays it, and it reports back what the
 * player says. The player and the renderer talk over two UNIX sockets, the
 * protocol of HiBy's /usr/bin/dmrd, which this program replaces (see
 * src/system/remote/dlna.h in Sonix Player):
 *
 *   /data/dmr_streamer   the player listens; this side connects, sends one
 *                        NUL-terminated command and, for get_*, reads one
 *                        NUL-terminated answer, then closes:
 *                          set_uri:<url>      set_meta:<key>:<value>
 *                          play               pause      stop
 *                          seek@<secs>        set_volume@<percent>
 *                          get_volume -> "<percent>"
 *                          get_position_info -> "<pos>@<dur>"  (seconds;
 *                            not needed: set_position below says it)
 *
 *   /data/dmr_control    this side listens; the player connects, sends one
 *                        NUL-terminated message, and closes:
 *                          play               it has started playing
 *                          stop               something else took the output
 *                          play_finish        the track ended on its own
 *                          next, previous     the keys on the device
 *                          set_position@<pos>@<dur>
 *                          exit               shut down
 *
 * "play" with a URL set since the last play starts that track from the top;
 * without one it resumes. So a track that was stopped, or that ended, is set
 * again before it is played again.
 *
 * Copyright (C) 2026 Sonix Player contributors. GPL-2.0-or-later, as
 * gmrender-resurrect.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "output_sonix.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <ixml.h>

#include "logging.h"
#include "output_module.h"

// Where the player has them. Overridable for testing off the device.
#ifndef STREAMER_SOCKET
#define STREAMER_SOCKET "/data/dmr_streamer"
#endif
#ifndef CONTROL_SOCKET
#define CONTROL_SOCKET "/data/dmr_control"
#endif

// The player answers at once or is not there: it is on the same device.
#define CONNECT_MS 1000
#define ANSWER_MS 1000

// Longest message either way: a set_uri with a long signed URL.
#define MESSAGE_MAX 4096

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static char *current_uri;	   // what the controller set
static char *current_meta;	   // its DIDL-Lite
static char *next_uri;		   // SetNextAVTransportURI, for gapless controllers
static char *next_meta;
static int uri_sent;		   // current_uri went to the player and was not played yet
static int active;			   // told to play, and not stopped or finished since
static output_transition_cb_t transition_cb;

// The player's last word on the position, for when it cannot be asked.
static int last_pos_secs, last_dur_secs;

static int muted;
static int volume_before_mute = 50;

static void replace(char **field, const char *value) {
	free(*field);
	*field = (value && value[0]) ? strdup(value) : NULL;
}

// --------------------------------------------------------------------------
// towards the player
// --------------------------------------------------------------------------

static int connect_with_timeout(int fd, const struct sockaddr *addr, socklen_t len) {
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		return connect(fd, addr, len);
	}
	int rc = connect(fd, addr, len);
	if (rc < 0 && (errno == EINPROGRESS || errno == EAGAIN)) {
		struct pollfd p = {.fd = fd, .events = POLLOUT};
		if (poll(&p, 1, CONNECT_MS) <= 0) {
			return -1;
		}
		int err = 0;
		socklen_t errlen = sizeof(err);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errlen) < 0 || err) {
			return -1;
		}
		rc = 0;
	}
	fcntl(fd, F_SETFL, flags);
	return rc;
}

// One command; with `answer`, waits for the reply. 0 on success.
static int to_player(const char *command, char *answer, size_t answer_size) {
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		return -1;
	}
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", STREAMER_SOCKET);

	struct timeval tv = {.tv_sec = ANSWER_MS / 1000, .tv_usec = (ANSWER_MS % 1000) * 1000};
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	int rc = -1;
	if (connect_with_timeout(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
		size_t len = strlen(command) + 1; // with the NUL: the player reads a C string
		if (send(fd, command, len, MSG_NOSIGNAL) == (ssize_t)len) {
			rc = 0;
			if (answer) {
				ssize_t got = recv(fd, answer, answer_size - 1, 0);
				if (got > 0) {
					answer[got] = '\0';
				} else {
					rc = -1;
				}
			}
		}
	}
	close(fd);

	if (rc != 0) {
		Log_error("sonix", "the player did not take '%.60s'", command);
	} else {
		Log_info("sonix", "-> %.200s%s%s", command, answer ? " <- " : "", answer ? answer : "");
	}
	return rc;
}

static void send_command(const char *format, const char *value) {
	char message[MESSAGE_MAX];
	snprintf(message, sizeof(message), format, value);
	to_player(message, NULL, 0);
}

// The text of the first element called `tag`, or NULL.
static char *didl_text(IXML_Document *doc, const char *tag) {
	IXML_NodeList *nodes = ixmlDocument_getElementsByTagName(doc, (DOMString)tag);
	char *text = NULL;
	if (nodes) {
		IXML_Node *element = ixmlNodeList_item(nodes, 0);
		IXML_Node *child = element ? ixmlNode_getFirstChild(element) : NULL;
		const char *value = child ? ixmlNode_getNodeValue(child) : NULL;
		if (value && value[0]) {
			text = strdup(value);
		}
		ixmlNodeList_free(nodes);
	}
	return text;
}

// The track's names, as the player shows them. "creator" too: some
// controllers send only dc:creator, others only upnp:artist, and the player
// sorts them out.
static void send_meta(const char *didl) {
	if (!didl || !didl[0]) {
		return;
	}
	IXML_Document *doc = ixmlParseBuffer(didl);
	if (!doc) {
		return;
	}
	static const struct {
		const char *tag, *key;
	} FIELDS[] = {
		{"dc:title", "title"},
		{"upnp:artist", "artist"},
		{"dc:creator", "creator"},
		{"upnp:album", "album"},
	};
	for (unsigned i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
		char *value = didl_text(doc, FIELDS[i].tag);
		if (value) {
			char message[MESSAGE_MAX];
			snprintf(message, sizeof(message), "set_meta:%s:%s", FIELDS[i].key, value);
			to_player(message, NULL, 0);
			free(value);
		}
	}
	ixmlDocument_free(doc);
}

// Hands `uri` to the player, the names after it: set_uri clears them there.
// Called with the lock held.
static void load_current(void) {
	if (!current_uri) {
		return;
	}
	send_command("set_uri:%s", current_uri);
	send_meta(current_meta);
	uri_sent = 1;
}

// --------------------------------------------------------------------------
// from the player
// --------------------------------------------------------------------------

static int control_fd = -1;
static pthread_t control_thread;

// The track ended, or the device's own next key was pressed: either the next
// URL the controller already gave is played, or the controller is told this
// one is over, and sends the next itself.
static void track_over(void) {
	output_transition_cb_t cb = NULL;
	enum PlayFeedback feedback = PLAY_STOPPED;

	pthread_mutex_lock(&lock);
	if (!active) {
		pthread_mutex_unlock(&lock);
		return;
	}
	if (next_uri) {
		replace(&current_uri, next_uri);
		replace(&current_meta, next_meta);
		replace(&next_uri, NULL);
		replace(&next_meta, NULL);
		last_pos_secs = last_dur_secs = 0;
		load_current();
		to_player("play", NULL, 0);
		uri_sent = 0;
		feedback = PLAY_STARTED_NEXT_STREAM;
	} else {
		active = 0;
	}
	cb = transition_cb;
	pthread_mutex_unlock(&lock);

	// Outside the lock: the callback takes the transport's own lock, and the
	// transport calls into this module with that one held.
	if (cb) {
		cb(feedback);
	}
}

static void handle_control(const char *message) {
	Log_info("sonix", "<- %s", message);

	int pos, dur;
	if (sscanf(message, "set_position@%d@%d", &pos, &dur) == 2) {
		pthread_mutex_lock(&lock);
		last_pos_secs = pos;
		last_dur_secs = dur;
		pthread_mutex_unlock(&lock);
	} else if (sscanf(message, "set_duration@%d", &dur) == 1) {
		pthread_mutex_lock(&lock);
		last_dur_secs = dur;
		pthread_mutex_unlock(&lock);
	} else if (strcmp(message, "play_finish") == 0 || strcmp(message, "next") == 0) {
		track_over();
	} else if (strcmp(message, "stop") == 0) {
		// Local playback took the output. The controller hears that this
		// renderer stopped; nothing is sent back to the player, which is
		// already doing something else.
		output_transition_cb_t cb = NULL;
		pthread_mutex_lock(&lock);
		if (active) {
			active = 0;
			cb = transition_cb;
		}
		pthread_mutex_unlock(&lock);
		if (cb) {
			cb(PLAY_STOPPED);
		}
	} else if (strcmp(message, "exit") == 0) {
		// The main loop ends on SIGTERM, says goodbye on the network and
		// returns from main().
		kill(getpid(), SIGTERM);
	}
	// "play", "previous" and the rest: nothing a renderer can act on. There
	// is no way to ask a controller for the previous track.
}

static void *control_worker(void *unused) {
	(void)unused;
	for (;;) {
		int client = accept(control_fd, NULL, NULL);
		if (client < 0) {
			if (errno == EINTR) {
				continue;
			}
			Log_error("sonix", "accept on %s: %s", CONTROL_SOCKET, strerror(errno));
			return NULL;
		}
		// A client that connects and sends nothing must not stop the others.
		struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
		setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

		char message[MESSAGE_MAX];
		ssize_t got = recv(client, message, sizeof(message) - 1, 0);
		close(client);
		if (got > 0) {
			message[got] = '\0';
			handle_control(message);
		}
	}
	return NULL;
}

// --------------------------------------------------------------------------
// the output module
// --------------------------------------------------------------------------

static int output_sonix_init(void) {
	unlink(CONTROL_SOCKET);
	control_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (control_fd < 0) {
		Log_error("sonix", "socket: %s", strerror(errno));
		return -1;
	}
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", CONTROL_SOCKET);
	if (bind(control_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(control_fd, 16) < 0) {
		Log_error("sonix", "%s: %s", CONTROL_SOCKET, strerror(errno));
		close(control_fd);
		control_fd = -1;
		return -1;
	}
	chmod(CONTROL_SOCKET, 0666);

	if (pthread_create(&control_thread, NULL, control_worker, NULL) != 0) {
		Log_error("sonix", "no control thread");
		return -1;
	}
	pthread_detach(control_thread);
	return 0;
}

static void output_sonix_set_uri(const char *uri, output_update_meta_cb_t meta_cb) {
	(void)meta_cb; // the player shows its own names; nothing comes back
	pthread_mutex_lock(&lock);
	replace(&current_uri, uri);
	last_pos_secs = last_dur_secs = 0;
	uri_sent = 0;
	if (current_uri) {
		load_current();
	}
	pthread_mutex_unlock(&lock);
}

static void output_sonix_set_meta(const char *didl) {
	pthread_mutex_lock(&lock);
	replace(&current_meta, didl);
	pthread_mutex_unlock(&lock);
}

static void output_sonix_set_next_uri(const char *uri) {
	pthread_mutex_lock(&lock);
	replace(&next_uri, uri);
	pthread_mutex_unlock(&lock);
}

static void output_sonix_set_next_meta(const char *didl) {
	pthread_mutex_lock(&lock);
	replace(&next_meta, didl);
	pthread_mutex_unlock(&lock);
}

static int output_sonix_play(output_transition_cb_t callback) {
	pthread_mutex_lock(&lock);
	transition_cb = callback;
	// After a stop or the end of the track the player has nothing loaded:
	// load it again, or "play" would mean "resume nothing".
	if (!active && !uri_sent) {
		load_current();
	}
	int rc = to_player("play", NULL, 0);
	if (rc == 0) {
		active = 1;
		uri_sent = 0;
	}
	pthread_mutex_unlock(&lock);
	return rc;
}

static int output_sonix_pause(void) { return to_player("pause", NULL, 0); }

static int output_sonix_stop(void) {
	pthread_mutex_lock(&lock);
	active = 0;
	uri_sent = 0;
	pthread_mutex_unlock(&lock);
	return to_player("stop", NULL, 0);
}

static int output_sonix_seek(gint64 position_nanos) {
	char message[48];
	snprintf(message, sizeof(message), "seek@%d", (int)(position_nanos / 1000000000LL));
	return to_player(message, NULL, 0);
}

// From what the player last said: it sends set_position@<pos>@<dur> once a
// second while the track is its (and nothing while paused, when nothing
// changes). Not asked over the socket: the transport calls this twice a second
// with its lock held, playing or not.
static int output_sonix_get_position(gint64 *track_duration, gint64 *track_pos) {
	pthread_mutex_lock(&lock);
	int pos = last_pos_secs, dur = last_dur_secs;
	pthread_mutex_unlock(&lock);
	*track_pos = (gint64)pos * 1000000000LL;
	*track_duration = (gint64)dur * 1000000000LL;
	return 0;
}

// gmrender gives the output an amplitude, made from the controller's 0..100
// by its own curve (upnp_control.c): 0..50 is -60..-20 dB, 50..100 is
// -20..0 dB. The player takes the 0..100 itself, so the curve is undone here,
// and done again for what the player reports.
#define VOL_MIN_DB -60.0
#define VOL_MID_DB -20.0
#define VOL_MAX_DB 0.0
#define VOL_MID_POINT 50

static int fraction_to_percent(float fraction) {
	if (fraction <= 0.0f) {
		return 0;
	}
	double db = 20.0 * log10(fraction);
	double level;
	if (db <= VOL_MIN_DB) {
		level = 0;
	} else if (db < VOL_MID_DB) {
		level = (db - VOL_MIN_DB) * VOL_MID_POINT / (VOL_MID_DB - VOL_MIN_DB);
	} else if (db < VOL_MAX_DB) {
		level = (db - VOL_MID_DB) * (100 - VOL_MID_POINT) / (VOL_MAX_DB - VOL_MID_DB) + VOL_MID_POINT;
	} else {
		level = 100;
	}
	return (int)(level + 0.5);
}

static float percent_to_fraction(int percent) {
	if (percent < 0) {
		percent = 0;
	} else if (percent > 100) {
		percent = 100;
	}
	double db = percent < VOL_MID_POINT
					? VOL_MIN_DB + (VOL_MID_DB - VOL_MIN_DB) / VOL_MID_POINT * percent
					: VOL_MID_DB + (VOL_MAX_DB - VOL_MID_DB) / (100 - VOL_MID_POINT) * (percent - VOL_MID_POINT);
	return (float)pow(10.0, db / 20.0);
}

static int player_volume(void) {
	char answer[32];
	int percent;
	if (to_player("get_volume", answer, sizeof(answer)) == 0 && sscanf(answer, "%d", &percent) == 1) {
		return percent;
	}
	return -1;
}

static int set_player_volume(int percent) {
	char message[32];
	snprintf(message, sizeof(message), "set_volume@%d", percent);
	return to_player(message, NULL, 0);
}

static int output_sonix_get_volume(float *value) {
	pthread_mutex_lock(&lock);
	int m = muted, before = volume_before_mute;
	pthread_mutex_unlock(&lock);
	if (m) {
		*value = percent_to_fraction(before);
		return 0;
	}
	int percent = player_volume();
	if (percent < 0) {
		return -1;
	}
	*value = percent_to_fraction(percent);
	return 0;
}

static int output_sonix_set_volume(float value) {
	int percent = fraction_to_percent(value);
	pthread_mutex_lock(&lock);
	int m = muted;
	volume_before_mute = percent;
	pthread_mutex_unlock(&lock);
	return m ? 0 : set_player_volume(percent); // unmuting applies it
}

static int output_sonix_get_mute(int *value) {
	pthread_mutex_lock(&lock);
	*value = muted;
	pthread_mutex_unlock(&lock);
	return 0;
}

// The player has no mute of its own: volume 0, and back.
static int output_sonix_set_mute(int value) {
	pthread_mutex_lock(&lock);
	int was = muted;
	pthread_mutex_unlock(&lock);
	if (value && !was) {
		int percent = player_volume();
		pthread_mutex_lock(&lock);
		if (percent >= 0) {
			volume_before_mute = percent;
		}
		muted = 1;
		pthread_mutex_unlock(&lock);
		return set_player_volume(0);
	}
	if (!value && was) {
		pthread_mutex_lock(&lock);
		muted = 0;
		int restore = volume_before_mute;
		pthread_mutex_unlock(&lock);
		return set_player_volume(restore);
	}
	return 0;
}

struct output_module sonix_output = {
	.shortname = "sonix",
	.description = "Sonix Player, over /data/dmr_streamer and /data/dmr_control",
	.init = output_sonix_init,
	.set_uri = output_sonix_set_uri,
	.set_next_uri = output_sonix_set_next_uri,
	.set_meta = output_sonix_set_meta,
	.set_next_meta = output_sonix_set_next_meta,
	.play = output_sonix_play,
	.stop = output_sonix_stop,
	.pause = output_sonix_pause,
	.seek = output_sonix_seek,
	.get_position = output_sonix_get_position,
	.get_volume = output_sonix_get_volume,
	.set_volume = output_sonix_set_volume,
	.get_mute = output_sonix_get_mute,
	.set_mute = output_sonix_set_mute,
};
