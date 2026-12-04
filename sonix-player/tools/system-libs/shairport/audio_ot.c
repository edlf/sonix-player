/*
 * audio_ot.c - Shairport output to Sonix Player ("-o ot")
 *
 * The audio and the track's names go to the player over two UNIX sockets,
 * the protocol of the shairport HiBy shipped, which this build replaces (see
 * src/system/remote/airplay.c in Sonix Player):
 *
 *   /var/run/airplay_socket_server   raw S16_LE stereo at 44100 Hz, one
 *                                    connection for the life of the process,
 *                                    made in init(). No pacing here: the
 *                                    player's reads are the clock, as they
 *                                    were with the stock one.
 *
 *   /var/run/airplay_meta_server     one connection per message, at most
 *                                    383 bytes, no terminator:
 *                                      AIRPLAY:CONNECT
 *                                      AIRPLAY:TITLE:<len>:<text>  (also
 *                                        ARTIST, ALBUM, GENRE)
 *                                      AIRPLAY:COVER:<path>
 *                                      AIRPLAY:NO_COVER
 *                                      AIRPLAY:OT_CLOSE   playback stopped
 *                                      AIRPLAY:SERVER_CLOSE   on the way out
 *
 * Copyright (c) 2026 Sonix Player contributors. MIT licence, as Shairport
 * (see LICENSES).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "audio.h"
#include "common.h"
#include "ot.h"

// Where the player has them. Overridable for testing off the device.
#ifndef PCM_SOCKET
#define PCM_SOCKET "/var/run/airplay_socket_server"
#endif
#ifndef META_SOCKET
#define META_SOCKET "/var/run/airplay_meta_server"
#endif

// The player's read is a single recv() into 385 bytes, one of them its own
// terminator.
#define META_MAX 383

static int pcm_fd = -1;

static int connect_to(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// Safe from a signal handler (shutdown runs in one): socket, connect, send
// and close only.
void ot_meta(const char *message, size_t len) {
    if (len > META_MAX)
        len = META_MAX;
    int fd = connect_to(META_SOCKET);
    if (fd < 0)
        return;
    ssize_t ignored = send(fd, message, len, MSG_NOSIGNAL);
    (void)ignored;
    close(fd);
}

void ot_meta_flag(const char *flag) {
    ot_meta(flag, strlen(flag));
}

// "AIRPLAY:<KEY>:<len>:<text>", the text cut to fit on a character boundary.
void ot_meta_text(const char *key, const char *text) {
    char message[META_MAX + 1];
    if (!text)
        text = "";

    size_t len = strlen(text);
    for (;;) {
        int head = snprintf(message, sizeof(message), "AIRPLAY:%s:%u:", key, (unsigned)len);
        if (head < 0)
            return;
        if ((size_t)head + len <= META_MAX)
            break;
        len = META_MAX - (size_t)head;
        // Back off the continuation bytes of a split UTF-8 character.
        while (len > 0 && ((unsigned char)text[len] & 0xc0) == 0x80)
            len--;
    }
    size_t head = strlen(message);
    memcpy(message + head, text, len);
    ot_meta(message, head + len);
}

static void pcm_connect(void) {
    if (pcm_fd >= 0)
        return;
    pcm_fd = connect_to(PCM_SOCKET);
    if (pcm_fd < 0)
        warn("ot: %s: %s", PCM_SOCKET, strerror(errno));
}

static int init(int argc, char **argv) {
    (void)argc;
    (void)argv;
    // The player listens before it starts us. If it does not, start() tries
    // again.
    pcm_connect();
    return 0;
}

static void deinit(void) {
    ot_meta_flag("AIRPLAY:SERVER_CLOSE");
    if (pcm_fd >= 0) {
        close(pcm_fd);
        pcm_fd = -1;
    }
}

static void start(int sample_rate) {
    if (sample_rate != 44100)
        warn("ot: %d Hz; the player takes 44100 Hz", sample_rate);
    pcm_connect();
}

static void play(short buf[], int samples) {
    if (pcm_fd < 0)
        return;

    const char *p = (const char *)buf;
    size_t left = (size_t)samples * 4;
    while (left > 0) {
        ssize_t sent = send(pcm_fd, p, left, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR)
                continue;
            warn("ot: the player closed the audio socket");
            close(pcm_fd);
            pcm_fd = -1;
            return;
        }
        p += sent;
        left -= (size_t)sent;
    }
}

static void stop(void) {
    ot_meta_flag("AIRPLAY:OT_CLOSE");
}

static void help(void) {
    printf("    ot has no options: it sends to Sonix Player, over\n"
           "    " PCM_SOCKET " and " META_SOCKET ".\n");
}

audio_output audio_ot = {
    .name = "ot",
    .help = &help,
    .init = &init,
    .deinit = &deinit,
    .start = &start,
    .stop = &stop,
    .play = &play,
    .volume = NULL // Shairport applies the sender's volume itself
};
