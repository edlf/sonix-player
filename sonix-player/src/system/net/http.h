#ifndef HTTP_H
#define HTTP_H

#include <stdbool.h>
#include <stddef.h>

// A very small HTTP/1.1 client.
//
// http:// goes over a plain socket. https:// goes over the OpenSSL the device
// already ships, opened at run time -- see tls.h for why it is loaded that way
// and where the certificates come from. When OpenSSL or the certificate bundle
// is missing an https:// URL fails with a reason the user can act on, and
// everything http:// carries on working.
//
// Two shapes of request:
//
//   http_get()         a whole small response into memory -- an API's JSON.
//   http_stream_open() headers read, body left on the socket -- a download
//                      too large to buffer.
//
// Everything blocks, so nothing here may be called from the UI thread. Both
// calls take a timeout in seconds that bounds the connect and every read, so a
// server that accepts the connection and then says nothing cannot wedge the
// caller's thread forever.

// What the server is told this client is: a descriptive agent of the form
// appname/version.
#define HTTP_USER_AGENT "SonixPlayer/1.0"

// Fetches `url` into a freshly malloc'd, NUL-terminated buffer. The caller
// frees it. `out_len` may be NULL. Redirects (301/302/303/307/308) are
// followed, up to HTTP_MAX_REDIRECTS, and may cross between http and https in
// either direction -- which real redirects do constantly.
//
// Returns false on any failure, leaving *out untouched. `limit` caps how much
// body is kept; a longer response is truncated rather than allowed to eat the
// heap.
#define HTTP_MAX_REDIRECTS 5
bool http_get(const char *url, char **out, size_t *out_len, size_t limit, int timeout_secs);

// The same, for callers talking to an API.
//
//   extra_headers   lines already terminated with "\r\n", one per header, or
//                   NULL.
//   want_error_body true keeps the body of a 4xx instead of discarding it: that
//                   is where an API says why it refused, which is what should
//                   be shown instead of a generic failure. 5xx and empty bodies
//                   remain failures.
//   status_out      the status code, or NULL.
bool http_get_ex(const char *url, const char *extra_headers, bool want_error_body, char **out, size_t *out_len,
				 size_t limit, int timeout_secs, int *status_out);

// How much is read at once while looking for the end of the headers. The
// release-download redirect from github.com carries over 5 KB of them, with
// the Location past the fourth kilobyte and close to a kilobyte long.
#define HTTP_HEADER_BUFFER 8192

// A stream whose body is read a piece at a time.
typedef struct {
	int fd;

	// The TLS session riding on that fd, or NULL for a plain http:// stream.
	// Opaque here on purpose: http.h is included in places that have no
	// business knowing OpenSSL exists.
	void *tls;

	// From the response headers, when the server sent them.
	char content_type[64]; // e.g. "audio/mpeg"

	// Content-Length, or 0 when the server does not send it -- almost never
	// for a downloaded file.
	long content_length;

	// Body bytes already read while parsing the headers. The first read has
	// to hand these back before touching the socket again.
	//
	// This MUST be at least as big as the buffer the header parser reads
	// into: one TCP segment can carry the headers and several kilobytes of
	// body, and a lead buffer too small to hold the overshoot loses those
	// bytes.
	char lead[HTTP_HEADER_BUFFER];
	int lead_len;
	int lead_pos;
} http_stream_t;

// Connects, sends the request, reads the response
// headers and stops there. Returns false if the URL is neither http:// nor
// https://, the host does not resolve, the connection or the TLS handshake
// fails, or the status is not 200.
bool http_stream_open(http_stream_t *st, const char *url, int timeout_secs);

// Reads up to `len` bytes of the body into buf. Returns the number of bytes
// read, 0 at end of stream, -1 on error.
int http_stream_read(http_stream_t *st, void *buf, int len);

void http_stream_close(http_stream_t *st);

// Wakes a reader blocked in http_stream_read() from another thread: shuts the
// socket down so the pending recv() returns at once instead of sitting out the
// receive timeout. The stream stays valid (its owner still has to close it);
// every read from here on simply fails.
//
// It works the same under TLS, and for the same reason: SSL_read is sitting in
// a recv() on that fd like everything else, and a shut-down socket ends it.
//
// This is what makes cancelling a download immediate: without it a server that
// has gone quiet holds its thread for the whole receive timeout.
void http_stream_wake(http_stream_t *st);

// Why the last http_get() or http_stream_open() on THIS thread failed, when
// the reason is one a person could act on -- a device clock so wrong that
// every certificate looks expired, a missing certificate bundle, a name that
// does not match. NULL when there is nothing useful to say, which is the usual
// case for an ordinary network failure.
//
// Per thread on purpose: the update check, lrclib and the AutoEQ
// download all use this file and must not overwrite each other's answer.
const char *http_last_error(void);

// Percent-encodes `in` into `out` for use inside a URL path segment or query
// value. Returns out.
char *http_url_encode(const char *in, char *out, size_t out_size);

#endif /* HTTP_H */
