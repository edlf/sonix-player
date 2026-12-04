/* glib.c - see glib.h.
 *
 * Copyright (C) 2026 Sonix Player contributors. GPL-2.0-or-later, as
 * gmrender-resurrect.
 */
#include "glib.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *xmalloc(size_t n) {
	void *p = malloc(n ? n : 1);
	if (!p) {
		fputs("out of memory\n", stderr);
		abort();
	}
	return p;
}

/* --- GSList ------------------------------------------------------------- */

static GSList *link_new(gpointer data, GSList *next) {
	GSList *l = xmalloc(sizeof(*l));
	l->data = data;
	l->next = next;
	return l;
}

GSList *g_slist_prepend(GSList *list, gpointer data) { return link_new(data, list); }

/* After any equal elements, as GLib does. */
GSList *g_slist_insert_sorted(GSList *list, gpointer data, GCompareFunc func) {
	GSList **at = &list;
	while (*at && func((*at)->data, data) <= 0) {
		at = &(*at)->next;
	}
	*at = link_new(data, *at);
	return list;
}

GSList *g_slist_find_custom(GSList *list, gconstpointer data, GCompareFunc func) {
	for (; list; list = list->next) {
		if (func(list->data, data) == 0) {
			return list;
		}
	}
	return NULL;
}

GSList *g_slist_delete_link(GSList *list, GSList *link) {
	for (GSList **at = &list; *at; at = &(*at)->next) {
		if (*at == link) {
			*at = link->next;
			free(link);
			break;
		}
	}
	return list;
}

void g_slist_foreach(GSList *list, GFunc func, gpointer user_data) {
	while (list) {
		GSList *next = list->next; /* func may free the element's data */
		func(list->data, user_data);
		list = next;
	}
}

void g_slist_free_full(GSList *list, GDestroyNotify free_func) {
	while (list) {
		GSList *next = list->next;
		if (free_func) {
			free_func(list->data);
		}
		free(list);
		list = next;
	}
}

/* --- GString ------------------------------------------------------------ */

static void string_reserve(GString *s, gsize need) {
	if (need + 1 <= s->allocated_len) {
		return;
	}
	gsize size = s->allocated_len ? s->allocated_len : 64;
	while (size < need + 1) {
		size *= 2;
	}
	char *p = realloc(s->str, size);
	if (!p) {
		fputs("out of memory\n", stderr);
		abort();
	}
	s->str = p;
	s->allocated_len = size;
}

GString *g_string_new(const gchar *init) {
	GString *s = xmalloc(sizeof(*s));
	s->str = NULL;
	s->len = 0;
	s->allocated_len = 0;
	gsize n = init ? strlen(init) : 0;
	string_reserve(s, n);
	if (n) {
		memcpy(s->str, init, n);
	}
	s->len = n;
	s->str[n] = '\0';
	return s;
}

GString *g_string_append_printf(GString *s, const gchar *format, ...) {
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(NULL, 0, format, ap);
	va_end(ap);
	if (n <= 0) {
		return s;
	}
	string_reserve(s, s->len + (gsize)n);
	va_start(ap, format);
	vsnprintf(s->str + s->len, (size_t)n + 1, format, ap);
	va_end(ap);
	s->len += (gsize)n;
	return s;
}

GString *g_string_truncate(GString *s, gsize len) {
	if (len < s->len) {
		s->len = len;
		s->str[len] = '\0';
	}
	return s;
}

gchar *g_string_free(GString *s, gboolean free_segment) {
	gchar *str = s->str;
	free(s);
	if (free_segment) {
		free(str);
		return NULL;
	}
	return str;
}

/* --- GError ------------------------------------------------------------- */

void g_error_free(GError *error) {
	if (error) {
		free(error->message);
		free(error);
	}
}

static void set_error(GError **error, const char *format, ...) {
	if (!error) {
		return;
	}
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(NULL, 0, format, ap);
	va_end(ap);
	GError *e = xmalloc(sizeof(*e));
	e->domain = 0;
	e->code = 0;
	e->message = xmalloc((size_t)(n > 0 ? n : 0) + 1);
	va_start(ap, format);
	vsnprintf(e->message, (size_t)(n > 0 ? n : 0) + 1, format, ap);
	va_end(ap);
	*error = e;
}

/* --- options ------------------------------------------------------------ */

#define MAX_GROUPS 8

struct _GOptionContext {
	const gchar *parameter_string;
	const GOptionEntry *groups[MAX_GROUPS];
	int ngroups;
};

GOptionContext *g_option_context_new(const gchar *parameter_string) {
	GOptionContext *c = xmalloc(sizeof(*c));
	memset(c, 0, sizeof(*c));
	c->parameter_string = parameter_string;
	return c;
}

void g_option_context_add_main_entries(GOptionContext *c, const GOptionEntry *entries, const gchar *domain) {
	(void)domain;
	if (c->ngroups < MAX_GROUPS) {
		c->groups[c->ngroups++] = entries;
	}
}

void g_option_context_free(GOptionContext *c) { free(c); }

static const GOptionEntry *find_long(GOptionContext *c, const char *name, size_t len) {
	for (int g = 0; g < c->ngroups; g++) {
		for (const GOptionEntry *e = c->groups[g]; e->long_name; e++) {
			if (strlen(e->long_name) == len && strncmp(e->long_name, name, len) == 0) {
				return e;
			}
		}
	}
	return NULL;
}

static const GOptionEntry *find_short(GOptionContext *c, char name) {
	for (int g = 0; g < c->ngroups; g++) {
		for (const GOptionEntry *e = c->groups[g]; e->long_name; e++) {
			if (e->short_name && e->short_name == name) {
				return e;
			}
		}
	}
	return NULL;
}

static void print_help(GOptionContext *c, const char *prog) {
	printf("Usage:\n  %s [OPTION...] %s\n\n", prog, c->parameter_string ? c->parameter_string : "");
	printf("  -h, --help\n      Show help options\n");
	for (int g = 0; g < c->ngroups; g++) {
		for (const GOptionEntry *e = c->groups[g]; e->long_name; e++) {
			const char *value = e->arg == G_OPTION_ARG_NONE ? "" : e->arg == G_OPTION_ARG_INT ? "=NUMBER" : "=STRING";
			if (e->short_name) {
				printf("  -%c, --%s%s\n", e->short_name, e->long_name, value);
			} else {
				printf("  --%s%s\n", e->long_name, value);
			}
			if (e->description) {
				printf("      %s\n", e->description);
			}
		}
	}
}

static gboolean store(const GOptionEntry *e, const char *value, const char *spelled, GError **error) {
	switch (e->arg) {
	case G_OPTION_ARG_NONE:
		*(gboolean *)e->arg_data = TRUE;
		return TRUE;
	case G_OPTION_ARG_STRING:
		/* Pointing into argv, which outlives the program's use of it. */
		*(const gchar **)e->arg_data = value;
		return TRUE;
	case G_OPTION_ARG_INT: {
		char *end;
		errno = 0;
		long n = strtol(value, &end, 0);
		if (errno || end == value || *end) {
			set_error(error, "Cannot parse integer value '%s' for %s", value, spelled);
			return FALSE;
		}
		*(gint *)e->arg_data = (gint)n;
		return TRUE;
	}
	}
	return FALSE;
}

gboolean g_option_context_parse(GOptionContext *c, gint *argc, gchar ***argv, GError **error) {
	int n = *argc;
	char **v = *argv;
	int kept = 1;

	for (int i = 1; i < n; i++) {
		char *arg = v[i];

		if (strcmp(arg, "--") == 0) {
			while (++i < n) {
				v[kept++] = v[i];
			}
			break;
		}

		if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0 || strcmp(arg, "-?") == 0) {
			print_help(c, v[0]);
			exit(0);
		}

		if (arg[0] == '-' && arg[1] == '-') {
			const char *name = arg + 2;
			const char *eq = strchr(name, '=');
			size_t len = eq ? (size_t)(eq - name) : strlen(name);
			const GOptionEntry *e = find_long(c, name, len);
			if (!e) {
				set_error(error, "Unknown option %s", arg);
				return FALSE;
			}
			const char *value = NULL;
			if (e->arg != G_OPTION_ARG_NONE) {
				if (eq) {
					value = eq + 1;
				} else if (i + 1 < n) {
					value = v[++i];
				} else {
					set_error(error, "Missing argument for --%s", e->long_name);
					return FALSE;
				}
			} else if (eq) {
				set_error(error, "Option --%s takes no argument", e->long_name);
				return FALSE;
			}
			if (!store(e, value, arg, error)) {
				return FALSE;
			}
			continue;
		}

		if (arg[0] == '-' && arg[1]) {
			/* -x, -xVALUE, -x VALUE, and flags grouped as -ab */
			for (const char *p = arg + 1; *p; p++) {
				const GOptionEntry *e = find_short(c, *p);
				if (!e) {
					set_error(error, "Unknown option -%c", *p);
					return FALSE;
				}
				char spelled[3] = {'-', *p, '\0'};
				if (e->arg == G_OPTION_ARG_NONE) {
					store(e, NULL, spelled, error);
					continue;
				}
				const char *value;
				if (p[1]) {
					value = p + 1;
				} else if (i + 1 < n) {
					value = v[++i];
				} else {
					set_error(error, "Missing argument for %s", spelled);
					return FALSE;
				}
				if (!store(e, value, spelled, error)) {
					return FALSE;
				}
				break;
			}
			continue;
		}

		v[kept++] = arg; /* not an option: left for the program */
	}

	v[kept] = NULL;
	*argc = kept;
	return TRUE;
}

/* --- main loop ---------------------------------------------------------- */

struct _GMainLoop {
	int pipe_fd[2];
};

GMainLoop *g_main_loop_new(GMainContext *context, gboolean is_running) {
	(void)context;
	(void)is_running;
	GMainLoop *loop = xmalloc(sizeof(*loop));
	if (pipe(loop->pipe_fd) < 0) {
		perror("g_main_loop_new: pipe");
		abort();
	}
	return loop;
}

void g_main_loop_run(GMainLoop *loop) {
	char c;
	for (;;) {
		ssize_t got = read(loop->pipe_fd[0], &c, 1);
		if (got == 1 || (got < 0 && errno != EINTR)) {
			return;
		}
	}
}

/* Async-signal-safe: one write(). */
void g_main_loop_quit(GMainLoop *loop) {
	if (loop) {
		ssize_t ignored = write(loop->pipe_fd[1], "q", 1);
		(void)ignored;
	}
}
