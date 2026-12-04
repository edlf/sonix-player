/* glib.h - the part of GLib that gmrender-resurrect uses, without GLib.
 *
 * gmrender only needs GLib for its GStreamer output. Without that output,
 * what is left is option parsing, a main loop that waits for a signal, a
 * sorted list of strings and one growing string. This header and glib.c
 * provide exactly those, so the renderer links against nothing but libupnp
 * and the C library.
 *
 * Only the calls gmrender makes are here, with GLib's semantics where gmrender
 * relies on them. Anything else fails to compile, which is the point: a newer
 * gmrender that needs more says so at build time.
 *
 * Copyright (C) 2026 Sonix Player contributors. GPL-2.0-or-later, as
 * gmrender-resurrect.
 */
#ifndef SONIX_GLIB_SHIM_H
#define SONIX_GLIB_SHIM_H

#include <stddef.h>
#include <stdint.h>

/* gmrender checks this to skip the deprecated g_thread_init(). */
#define GLIB_MAJOR_VERSION 2
#define GLIB_MINOR_VERSION 62
#define GLIB_MICRO_VERSION 0
#define GLIB_CHECK_VERSION(major, minor, micro)                                                              \
	(GLIB_MAJOR_VERSION > (major) || (GLIB_MAJOR_VERSION == (major) && GLIB_MINOR_VERSION > (minor)) ||      \
	 (GLIB_MAJOR_VERSION == (major) && GLIB_MINOR_VERSION == (minor) && GLIB_MICRO_VERSION >= (micro)))

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

typedef int gboolean;
typedef char gchar;
typedef int gint;
typedef unsigned int guint;
typedef int64_t gint64;
typedef void *gpointer;
typedef const void *gconstpointer;
typedef size_t gsize;

typedef gint (*GCompareFunc)(gconstpointer a, gconstpointer b);
typedef void (*GFunc)(gpointer data, gpointer user_data);
typedef void (*GDestroyNotify)(gpointer data);

/* --- singly linked list ------------------------------------------------- */

typedef struct _GSList GSList;
struct _GSList {
	gpointer data;
	GSList *next;
};

#define g_slist_next(list) ((list) ? (list)->next : NULL)

GSList *g_slist_prepend(GSList *list, gpointer data);
GSList *g_slist_insert_sorted(GSList *list, gpointer data, GCompareFunc func);
GSList *g_slist_find_custom(GSList *list, gconstpointer data, GCompareFunc func);
GSList *g_slist_delete_link(GSList *list, GSList *link);
void g_slist_foreach(GSList *list, GFunc func, gpointer user_data);
void g_slist_free_full(GSList *list, GDestroyNotify free_func);

/* --- growing string ----------------------------------------------------- */

typedef struct {
	gchar *str;
	gsize len;
	gsize allocated_len;
} GString;

GString *g_string_new(const gchar *init);
GString *g_string_append_printf(GString *string, const gchar *format, ...) __attribute__((format(printf, 2, 3)));
GString *g_string_truncate(GString *string, gsize len);
gchar *g_string_free(GString *string, gboolean free_segment);

/* --- errors -------------------------------------------------------------- */

typedef struct {
	int domain;
	gint code;
	gchar *message;
} GError;

void g_error_free(GError *error);

/* --- command line options ------------------------------------------------
 *
 * Long options as --name or --name=value, short ones as -x value or -xvalue;
 * an argument that is not an option stops nothing and is left in argv, as
 * GLib does. Unknown options are an error.
 */

typedef enum {
	G_OPTION_ARG_NONE,
	G_OPTION_ARG_STRING,
	G_OPTION_ARG_INT,
} GOptionArg;

typedef struct {
	const gchar *long_name;
	gchar short_name;
	gint flags;
	GOptionArg arg;
	gpointer arg_data;
	const gchar *description;
	const gchar *arg_description;
} GOptionEntry;

typedef struct _GOptionContext GOptionContext;

GOptionContext *g_option_context_new(const gchar *parameter_string);
void g_option_context_add_main_entries(GOptionContext *context, const GOptionEntry *entries,
									   const gchar *translation_domain);
gboolean g_option_context_parse(GOptionContext *context, gint *argc, gchar ***argv, GError **error);
void g_option_context_free(GOptionContext *context);

/* --- main loop ------------------------------------------------------------
 *
 * gmrender's loop does nothing but wait to be told to quit, and is told so
 * from a signal handler: g_main_loop_quit() only writes to a pipe, which is
 * safe there.
 */

typedef struct _GMainContext GMainContext;
typedef struct _GMainLoop GMainLoop;

GMainLoop *g_main_loop_new(GMainContext *context, gboolean is_running);
void g_main_loop_run(GMainLoop *loop);
void g_main_loop_quit(GMainLoop *loop);

#endif /* SONIX_GLIB_SHIM_H */
