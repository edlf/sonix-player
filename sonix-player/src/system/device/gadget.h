#ifndef GADGET_H
#define GADGET_H

#include <stdbool.h>
#include <stddef.h>

// USB gadget plumbing through configfs, in plain C: what usb.c (the card
// reader) and adb.c (ADB's gadget) used to do with shell one-liners. A fork of
// the player to run a shell costs page tables for its whole address space, and
// some of these run on the standby and wake path, with music playing.
//
// Every write is what `echo value > file` writes: the value and a newline.
// configfs and the gadget drivers take a trailing newline off, and an empty
// value -- a lone newline -- is how a UDC is unbound and a LUN emptied.

#define GADGET_CONFIGFS "/sys/kernel/config"
#define GADGET_ROOT GADGET_CONFIGFS "/usb_gadget"

// Writes value + "\n" to dir/name (dir NULL: name is the whole path). False if
// the file cannot be opened or the driver refuses the value.
bool gadget_attr(const char *dir, const char *name, const char *value);

// Mounts configfs on /sys/kernel/config unless the usb_gadget directory is
// already there.
bool gadget_configfs_mount(void);

// mkdir -p dir/sub (sub may be NULL).
bool gadget_mkdirs(const char *dir, const char *sub);

// Links dir/functions/<function> into dir/configs/<config> unless the link is
// there. configfs resolves link targets from the caller's working directory,
// so the target is given absolute.
bool gadget_link(const char *dir, const char *function, const char *config);

// Removes that link, then the function directory. Missing is fine.
void gadget_remove_function(const char *dir, const char *function, const char *config);

// The name of the first USB device controller in /sys/class/udc.
bool gadget_first_udc(char *out, size_t out_size);

// True when dir/UDC names a controller.
bool gadget_is_bound(const char *dir);

// Binds dir to the first controller. Does nothing and answers true if it is
// bound already.
bool gadget_bind(const char *dir);

// Lets go of the controller (writes an empty line to dir/UDC).
bool gadget_unbind(const char *dir);

// Unbinds every gadget under GADGET_ROOT.
void gadget_unbind_all(void);

// Logs the state of every controller ("usb: udc <name>: configured").
void gadget_log_udc_state(void);

#endif /* GADGET_H */
