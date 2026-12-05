#ifndef WEBCGI_H
#define WEBCGI_H

#include <stddef.h>

// The Wi-Fi transfer page's CGI programs: sonix_webcgi (webcgi/sonix_webcgi.c
// in this repository), a small program of its own, not the player.
//
// The firmware shipped six closed ones in /usr/share/web/cgi-bin -- list,
// upload, download, create, move and delete, built by Ingenic from sources
// that were never published, which built shell commands out of request paths
// and handed them to system(). And its list.cgi hid every name that starts
// with a dot, a byte compare on d_name[0] in the readdir loop that the page
// could do nothing about.
//
// sonix_webcgi answers all of them, busybox-style: it is linked into
// /usr/share/web under each name (Buildroot's sonix-player package makes the
// links), and answers the request its name says, one per run:
//
//     GET  list?path=<dir>[&hidden=1]   [{"path","name","ctime"[,"size"]}, ...]
//     GET  download?path=<file>         the file, as an attachment
//     POST create   path=<folder>       mkdir, one level
//     POST move     oldPath=&newPath=   rename(), never over another file
//     POST delete   path=<file|folder>  a folder with everything in it
//     POST upload   multipart: path=<folder>, files[]=<file>
//
// The forms are url-encoded. Success is 200 with {"path":...}; failure is a
// 4xx/5xx status with {"error":...}. The same requests and the same listing
// as the programs these replace, and the same rule about where: below
// /data/mnt, and nothing that changes the card's own mount point.
//
// "sonix-list" is the listing's name from when the firmware's programs still
// answered the rest; it is kept for a page cached from then.

// The names, NULL-terminated: what sonix_webcgi answers to, and what
// wifitransfer.c stops by name with the server (a CGI runs under its URL's
// name). The links themselves are buildroot/package/sonix-player's, and
// thttpd's cgipat is wifitransfer.c's: keep all three in step.
static const char *const webcgi_names[] = {"list", "sonix-list", "upload", "download", "create", "move", "delete", NULL};

#endif /* WEBCGI_H */
