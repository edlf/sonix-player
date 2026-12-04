#ifndef WEBCGI_H
#define WEBCGI_H

#include <stdbool.h>

// The player, wearing a second hat: the transfer page's CGI programs.
//
// The firmware shipped six closed ones in /usr/share/web/cgi-bin -- list,
// upload, download, create, move and delete, built by Ingenic from sources
// that were never published, which built shell commands out of request paths
// and handed them to system(). And its list.cgi hid every name that starts
// with a dot, a byte compare on d_name[0] in the readdir loop that the page
// could do nothing about.
//
// So the player answers all six itself, busybox-style: it is linked into
// thttpd's document root under each name (the packer puts the links in
// /usr/share/web, wifitransfer.c re-makes them in the copy thttpd serves),
// and main() checks whether it was run as one of them before it does anything
// else. If it was, it answers the one request and exits without ever opening
// a display.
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

// The names, NULL-terminated, for whoever makes the links.
extern const char *const webcgi_names[];

// True when this process was started by a web server rather than by the user.
// Call it first thing in main(); everything else in the player assumes it is
// the player.
bool webcgi_should_run(int argc, char **argv);

// Answers the request on stdout and returns the process exit code. Only
// meaningful when webcgi_should_run() said yes.
int webcgi_main(void);

#endif /* WEBCGI_H */
