/* -*- Mode: C; indent-tabs-mode: t; c-basic-offset: 8; tab-width: 8 -*- */
/*
 * Nemo is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * Nemo is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program; see the file COPYING.  If not,
 * write to the Free Software Foundation, Inc., 51 Franklin Street - Suite 500,
 * Boston, MA 02110-1335, USA.
 *
 */

#include <config.h>
#include "nemo-file.h"
#include "nemo-directory.h"
#include "nemo-file-utilities.h"
#include "nemo-search-engine-advanced.h"
#include "nemo-global-preferences.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include <gio/gio.h>
#include <gio/gunixinputstream.h>
#include <signal.h>
#include <unistd.h>

#define DEBUG_FLAG NEMO_DEBUG_SEARCH
#include "nemo-debug.h"

#ifndef GLIB_VERSION_2_70
#define g_pattern_spec_match g_pattern_match
#endif

#define SEARCH_HELPER_GROUP "Nemo Search Helper"

#define FILE_SEARCH_ONLY_BATCH_SIZE 500
#define CONTENT_SEARCH_BATCH_SIZE 1
#define SNIPPET_EXTEND_SIZE 100

/* File contents are searched in pieces of this size. A match has to fit in the
 * overlap to be found for certain when it lies across two pieces. */
#define CONTENT_CHUNK_SIZE (1024 * 1024)
#define CONTENT_OVERLAP_SIZE (64 * 1024)
#define CONTENT_LOOKBEHIND_SIZE 1024

/* Give up on a helper that hasn't written anything for this long. */
#define HELPER_TIMEOUT_MS (60 * 1000)
#define HELPER_DEFAULT_PRIORITY 100
#define HELPER_EXIT_CANNOT_START 127

typedef struct {
    gchar *filename;
    gchar *def_path;
    gchar *exec_format;
    gint priority;
    gint index; /* in the order they were loaded */
    gint cannot_start; /* atomic */
} SearchHelper;

typedef struct {
	NemoSearchEngineAdvanced *engine;
	GCancellable *cancellable;

	GList *mime_types;

	GQueue *directories; /* GFiles */

	GHashTable *visited;
    GHashTable *skip_folders;

	gint n_processed_files;
    GRegex *content_re;

    GRegex *filename_re;
    GList *filename_glob_patterns;

    GMutex hit_list_lock;
    GList *hit_list; // holds FileSearchResults

    gboolean show_hidden;
    gboolean count_hits;
    gboolean recurse;
    gboolean file_case_sensitive;
    gboolean file_use_regex;
    gboolean location_supports_content_search;
    gboolean invalid_pattern;

    GTimer *timer;
} SearchThreadData;

struct NemoSearchEngineAdvancedDetails {
	NemoQuery *query;

	SearchThreadData *active_search;

	gboolean query_finished;
};

G_DEFINE_TYPE (NemoSearchEngineAdvanced, nemo_search_engine_advanced,
	       NEMO_TYPE_SEARCH_ENGINE);

static GHashTable *search_helpers = NULL;

static void
search_helper_free (gpointer data)
{
    SearchHelper *helper = (SearchHelper *) data;
    g_free (helper->def_path);
    g_free (helper->exec_format);
    g_free (helper->filename);
    g_free (helper);
}

static void
search_helper_list_free (GList *helper_list)
{
    g_list_free_full (helper_list, (GDestroyNotify) search_helper_free);
}

static GList *
get_cat_helper_directories (void)
{
    gchar **data_dirs;
    gchar *path;
    guint i;
    GList *helper_dirs = NULL;

    data_dirs = (gchar **) g_get_system_data_dirs ();

    for (i = 0; i < g_strv_length (data_dirs); i++) {
        path = g_build_filename (data_dirs[i], NEMO_APP_NAME, "search-helpers", NULL);

        if (!g_file_test (path, G_FILE_TEST_EXISTS)) {
            g_free (path);
            continue;
        }

        helper_dirs = g_list_prepend (helper_dirs, path);
    }

    path = g_build_filename (g_get_user_data_dir (), NEMO_APP_NAME, "search-helpers", NULL);

    if (!g_file_test (path, G_FILE_TEST_EXISTS)) {
        g_mkdir_with_parents (path, DEFAULT_NEMO_DIRECTORY_MODE);
    }

    helper_dirs = g_list_prepend (helper_dirs, path);
    helper_dirs = g_list_reverse (helper_dirs);

    return helper_dirs;
}

static void
process_search_helper_file (const gchar *path)
{
    GKeyFile *key_file;
    gchar *exec_format = NULL;
    gchar **try_exec_list = NULL;
    gchar *abs_try_path = NULL;
    gchar **mime_types = NULL;
    gsize n_types;
    gint priority;
    static gint n_loaded = 0;
    gint i;

    DEBUG ("Loading search helper: %s", path);

    key_file = g_key_file_new();

    g_key_file_load_from_file (key_file, path, G_KEY_FILE_NONE, NULL);

    if (!g_key_file_has_group (key_file, SEARCH_HELPER_GROUP)) {
        g_warning ("Nemo search_helper file is missing group '%s' - %s", SEARCH_HELPER_GROUP, path);
        goto done;
    }

    if (!g_key_file_has_key (key_file, SEARCH_HELPER_GROUP, "TryExec", NULL) ||
        !g_key_file_has_key (key_file, SEARCH_HELPER_GROUP, "Exec", NULL) ||
        !g_key_file_has_key (key_file, SEARCH_HELPER_GROUP, "MimeType", NULL)) {
        g_warning ("Nemo search_helper file is missing mandatory fields - you must have TryExec, Exec and MimeType, "
                   "and MimeType list must terminate with a ; - %s", path);
        goto done;
    }

    try_exec_list = g_key_file_get_string_list (key_file, SEARCH_HELPER_GROUP, "TryExec", NULL, NULL);
    gboolean try_failed = FALSE;

    for (i = 0; i < g_strv_length (try_exec_list); i++) {
        abs_try_path = g_find_program_in_path (try_exec_list[i]);

        if (!abs_try_path) {
            DEBUG ("Skipping search helper '%s' - program is not available (%s)", path, try_exec_list[i]);
            try_failed = TRUE;
            break;
        }

        g_free (abs_try_path);
    }

    g_strfreev (try_exec_list);

    if (try_failed) {
        goto done;
    }

    n_types = 0;
    mime_types = g_key_file_get_string_list (key_file, SEARCH_HELPER_GROUP, "MimeType", &n_types, NULL);

    if (n_types == 0) {
        g_warning ("Nemo search_helper no mimetypes defined - %s", path);
        goto done;
    }

    exec_format = g_key_file_get_string (key_file, SEARCH_HELPER_GROUP, "Exec", NULL);

    if (exec_format == NULL) {
        g_warning ("Nemo search_helper could not retrieve Exec field - %s", path);
        goto done;
    }

    priority = HELPER_DEFAULT_PRIORITY;
    if (g_key_file_has_key (key_file, SEARCH_HELPER_GROUP, "Priority", NULL)) {
        priority = g_key_file_get_integer (key_file, SEARCH_HELPER_GROUP, "Priority", NULL);
    }

    n_loaded++;

    /* The helper table is keyed to mimetype strings, which will point to the same value */

    for (i = 0; i < n_types; i++) {
        SearchHelper *helper;
        GList *existing;
        const gchar *mime_type;

        mime_type = mime_types[i];

        helper = g_new0 (SearchHelper, 1);
        helper->filename = g_path_get_basename (path);
        helper->def_path = g_strdup (path);
        helper->exec_format = g_strdup (exec_format);
        helper->priority = priority;
        helper->index = n_loaded;

        existing = g_hash_table_lookup (search_helpers, mime_type);

        if (!existing) {
            existing = g_list_append (NULL, helper);
            g_hash_table_replace (search_helpers, g_strdup (mime_type), existing);
        } else {
            existing = g_list_append (existing, helper);
        }
    }

done:
    g_key_file_free (key_file);
    g_free (exec_format);

    if (mime_types != NULL) {
        g_strfreev (mime_types);
    }
}

static void
initialize_search_helpers (NemoSearchEngineAdvanced *engine)
{
    GList *dir_list, *d_iter;

    search_helpers = g_hash_table_new_full (g_str_hash, g_str_equal,
                                            g_free, (GDestroyNotify) search_helper_list_free);

    dir_list = get_cat_helper_directories ();

    for (d_iter = dir_list; d_iter != NULL; d_iter = d_iter->next) {
        GError *error;
        GDir *dir;
        const gchar *filename;
        const gchar *path;
        gchar **disabled_helpers;

        path = (const gchar *) d_iter->data;
        DEBUG ("Checking location '%s' for search helpers", path);

        error = NULL;

        dir = g_dir_open (path, 0, &error);
        if (error != NULL) {
            g_warning ("Could not load helper dir (%s): %s", path, error->message);
            g_clear_error (&error);
            continue;
        }

        disabled_helpers = g_settings_get_strv (nemo_search_preferences,
                                                NEMO_PLUGIN_PREFERENCES_DISABLED_SEARCH_HELPERS);

        while ((filename = g_dir_read_name (dir)) != NULL) {
            gchar *file_path;

            if (!g_str_has_suffix (filename, ".nemo_search_helper")) {
                continue;
            }

            if (g_strv_contains ((const gchar* const*) disabled_helpers, filename)) {
                DEBUG ("Skipping disabled search helper: '%s'", filename);
                continue;
            }

            file_path = g_build_filename (path, filename, NULL);
            process_search_helper_file (file_path);
            g_free (file_path);
        }

        g_dir_close (dir);
        g_strfreev (disabled_helpers);
    }

    g_list_free_full (dir_list, g_free);
}

void free_search_helpers (void)
{
    if (search_helpers != NULL) {
        g_hash_table_destroy (search_helpers);
        search_helpers = NULL;
    }
}

static void
finalize (GObject *object)
{
	NemoSearchEngineAdvanced *simple;

	simple = NEMO_SEARCH_ENGINE_ADVANCED (object);

	if (simple->details->query) {
		g_object_unref (simple->details->query);
		simple->details->query = NULL;
	}

	G_OBJECT_CLASS (nemo_search_engine_advanced_parent_class)->finalize (object);
}

static GRegex *
nemo_search_engine_advanced_create_filename_regex (NemoQuery  *query,
                                                   GError    **error)
{
    GRegexCompileFlags flags;
    g_autofree gchar *text = NULL;
    g_autofree gchar *normalized = NULL;
    g_autofree gchar *format = NULL;

    if (!nemo_query_get_use_file_regex (query)) {
        // No regex, but no error, only needed for nemo_search_engine_advanced_check_filename_pattern()
        return NULL;
    }

    text = nemo_query_get_file_pattern (query);
    normalized = g_utf8_normalize (text, -1, G_NORMALIZE_NFC);

    flags = G_REGEX_OPTIMIZE;

    format = g_settings_get_string (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_REGEX_FORMAT);
    if (g_strcmp0 (format, "javascript") == 0) {
        flags |= G_REGEX_JAVASCRIPT_COMPAT;
    }

    if (g_settings_get_boolean (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_USE_RAW)) {
        flags |= G_REGEX_RAW;
    }

    if (!nemo_query_get_file_case_sensitive (query)) {
        flags |= G_REGEX_CASELESS;
    }

    return g_regex_new (normalized,
                        flags,
                        0,
                        error);
}

static GRegex *
nemo_search_engine_advanced_create_content_regex (NemoQuery  *query,
                                                  GError    **error)
{
    GRegexCompileFlags flags;
    g_autofree gchar *text = NULL;
    g_autofree gchar *escaped = NULL;
    g_autofree gchar *format = NULL;

    text = nemo_query_get_content_pattern (query);

    if (nemo_query_get_use_content_regex (query)) {
        escaped = g_strdup (text);
    } else {
        escaped = g_regex_escape_string (text, -1);
    }

    flags = G_REGEX_MULTILINE |
            G_REGEX_OPTIMIZE;

    format = g_settings_get_string (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_REGEX_FORMAT);

    if (g_strcmp0 (format, "javascript") == 0) {
        flags |= G_REGEX_JAVASCRIPT_COMPAT;
    }

    if (g_settings_get_boolean (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_USE_RAW)) {
        flags |= G_REGEX_RAW;
    }

    if (!nemo_query_get_content_case_sensitive (query)) {
        flags |= G_REGEX_CASELESS;
    }

    return g_regex_new (escaped,
                        flags,
                        0,
                        error);
}

/* "/dev" covers "/dev/shm", but not "/devel". */
static gboolean
path_is_in_folder (const gchar *path,
                   const gchar *folder)
{
    gsize len = strlen (folder);

    while (len > 1 && folder[len - 1] == '/') {
        len--;
    }

    return len > 0 &&
           strncmp (path, folder, len) == 0 &&
           (path[len] == '\0' || path[len] == '/' || folder[len - 1] == '/');
}

static SearchThreadData *
search_thread_data_new (NemoSearchEngineAdvanced *engine,
			NemoQuery *query)
{
    GError *error = NULL;
    SearchThreadData *data;
    char *uri;
    GFile *location;
    gint i;

	data = g_new0 (SearchThreadData, 1);

    data->show_hidden = nemo_query_get_show_hidden (query);
	data->engine = engine;
	data->directories = g_queue_new ();
	data->visited = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
	uri = nemo_query_get_location (query);
	location = NULL;
	if (uri != NULL) {
		location = g_file_new_for_uri (uri);
        data->location_supports_content_search = g_file_is_native (location);
		g_free (uri);
	}
	if (location == NULL) {
		location = g_file_new_for_path ("/");
	}
	g_queue_push_tail (data->directories, location);

    data->file_case_sensitive = nemo_query_get_file_case_sensitive (query);
    data->file_use_regex = nemo_query_get_use_file_regex (query);

    if (data->file_use_regex) {
        data->filename_re = nemo_search_engine_advanced_create_filename_regex (query, &error);

        if (data->filename_re == NULL) {
            if (error != NULL) {
                g_warning ("Filename pattern is invalid: code %d - %s", error->code, error->message);
            }
            data->invalid_pattern = TRUE;
            g_clear_error (&error);
        } else {
            DEBUG ("regex is '%s'", g_regex_get_pattern (data->filename_re));
        }
    } else {
        gchar *text, *normalized, *cased;
        gchar **words;

        text = nemo_query_get_file_pattern (query);
        normalized = g_utf8_normalize (text, -1, G_NORMALIZE_NFC);

        if (!data->file_case_sensitive) {
            cased = g_utf8_strdown (normalized, -1);
        } else {
            cased = g_strdup (normalized);
        }

        /* In (< 6.6), whitespace between words was treated as AND, and implied a filename
         * must include *this* AND *that* AND *other*. To preserve this behavior, split
         * the search text and wrap segments individually (*segment*) if no wildcard characters
         * already included, and generate a GPatternSpec for each segment. */
        words = g_strsplit_set (cased, " \t\r\n", -1);
        data->filename_glob_patterns = NULL;

        for (gint i = 0; words[i] != NULL; i++) {
            if (words[i][0] != '\0') {
                g_autofree gchar *word_pattern = NULL;

                if (strchr (words[i], '*') == NULL && strchr (words[i], '?') == NULL) {
                    word_pattern = g_strdup_printf ("*%s*", words[i]);
                } else {
                    word_pattern = g_strdup (words[i]);
                }

                DEBUG ("pattern is '%s'", word_pattern);

                data->filename_glob_patterns = g_list_prepend (data->filename_glob_patterns,
                                                               g_pattern_spec_new (word_pattern));
            }
        }

        g_strfreev (words);

        data->filename_glob_patterns = g_list_reverse (data->filename_glob_patterns);

        if (data->filename_glob_patterns == NULL) {
            data->filename_glob_patterns = g_list_prepend (NULL, g_pattern_spec_new ("*"));
        }

        g_free (text);
        g_free (normalized);
        g_free (cased);
    }

    data->skip_folders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    gchar **folders_array = g_settings_get_strv (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_SKIP_FOLDERS);
    for (i = 0; i < g_strv_length (folders_array); i++) {
        /* Don't add an ancestor of the current location if it's in the skip list */
        if (g_file_peek_path (location) != NULL &&
            path_is_in_folder (g_file_peek_path (location), folders_array[i])) {
            DEBUG ("Ignoring skip folder that is an ancestor to the search root: '%s'", folders_array[i]);
            continue;
        }

        DEBUG ("Skipping folder in search: '%s'", folders_array[i]);
        g_hash_table_add (data->skip_folders, g_strdup (folders_array[i]));
    }
    g_strfreev (folders_array);

    data->count_hits = FALSE;

    gchar **saved_search_columns = g_settings_get_strv (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_VISIBLE_COLUMNS);
    if (g_strv_contains ((const gchar * const *) saved_search_columns, "search_result_count")) {
        data->count_hits = TRUE;
        DEBUG ("Counting search hits");
    } else {
        DEBUG ("Not counting search hits");
    }
    g_strfreev (saved_search_columns);

	data->mime_types = nemo_query_get_mime_types (query);
    data->recurse = nemo_query_get_recurse (query);
    data->file_case_sensitive = nemo_query_get_file_case_sensitive (query);

	data->cancellable = g_cancellable_new ();
    data->timer = g_timer_new ();

    g_mutex_init (&data->hit_list_lock);

    if (nemo_query_has_content_pattern (query)) {
        data->content_re = nemo_search_engine_advanced_create_content_regex (query, &error);

        if (data->content_re == NULL) {
            if (error != NULL) {
                // TODO: Maybe do something in the ui, make the info bar red?
                g_warning ("Content pattern is invalid: code %d - %s", error->code, error->message);
            }
            data->invalid_pattern = TRUE;
            g_clear_error (&error);
        } else {
            DEBUG ("regex is '%s'", g_regex_get_pattern (data->content_re));
        }
    }

	return data;
}

static void
search_thread_data_free (SearchThreadData *data)
{
	g_queue_foreach (data->directories,
			 (GFunc)g_object_unref, NULL);
	g_queue_free (data->directories);
	g_hash_table_destroy (data->visited);
    g_hash_table_destroy (data->skip_folders);
	g_object_unref (data->cancellable);
	g_list_free_full (data->mime_types, g_free);
	g_list_free_full (data->hit_list, (GDestroyNotify) file_search_result_free);
    g_clear_pointer (&data->content_re, g_regex_unref);
    g_clear_pointer (&data->filename_re, g_regex_unref);
    g_list_free_full (data->filename_glob_patterns, (GDestroyNotify) g_pattern_spec_free);
    g_timer_destroy (data->timer);
    g_mutex_clear (&data->hit_list_lock);

    g_free (data);
}

static gboolean
search_thread_done_idle (gpointer user_data)
{
	SearchThreadData *data;

	data = user_data;

	if (!g_cancellable_is_cancelled (data->cancellable)) {
		nemo_search_engine_finished (NEMO_SEARCH_ENGINE (data->engine));
		data->engine->details->active_search = NULL;
	}

    DEBUG ("Search took: %f seconds", g_timer_elapsed (data->timer, NULL));
	search_thread_data_free (data);

	return FALSE;
}

typedef struct {
	GList *hit_list;
	SearchThreadData *thread_data;
} SearchHits;


static gboolean
search_thread_add_hits_idle (gpointer user_data)
{
	SearchHits *hits;

	hits = user_data;

    if (!g_cancellable_is_cancelled (hits->thread_data->cancellable)) {
        nemo_search_engine_hits_added (NEMO_SEARCH_ENGINE (hits->thread_data->engine),
                                       hits->hit_list);
        g_list_free (hits->hit_list);
    } else {
        // FileSearchResults are normally freed in NemoSearchDirectory reset_file_list()
        g_list_free_full (hits->hit_list, (GDestroyNotify) file_search_result_free);
    }

	g_free (hits);

	return FALSE;
}

static void
send_batch (SearchThreadData *data)
{
	SearchHits *hits;

    g_mutex_lock (&data->hit_list_lock);
	data->n_processed_files = 0;

	if (data->hit_list) {
		hits = g_new0 (SearchHits, 1);
		hits->hit_list = data->hit_list;
		hits->thread_data = data;
		g_idle_add (search_thread_add_hits_idle, hits);
	}
	data->hit_list = NULL;
    g_mutex_unlock (&data->hit_list_lock);
}

#define STD_ATTRIBUTES \
	G_FILE_ATTRIBUTE_STANDARD_NAME "," \
	G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME "," \
	G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN "," \
	G_FILE_ATTRIBUTE_STANDARD_TYPE "," \
    G_FILE_ATTRIBUTE_STANDARD_SIZE "," \
    G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK "," \
	G_FILE_ATTRIBUTE_ID_FILE

#define CONTENT_SEARCH_ATTRIBUTES \
    G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE "," \
    G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE

/* Between fork and exec. The helper gets its own process group, so that
 * programs it runs can be stopped along with it. */
static void
helper_child_setup (gpointer user_data)
{
    setpgid (0, 0);
}

static void
stop_helper (GSubprocess *proc)
{
    const gchar *identifier = g_subprocess_get_identifier (proc);
    pid_t pid;
    gint i;

    if (identifier == NULL) {
        return;
    }

    /* Ask first, a helper may have temporary files to clean up. */
    pid = atoi (identifier);
    kill (-pid, SIGTERM);

    for (i = 0; i < 40 && g_subprocess_get_identifier (proc) != NULL; i++) {
        g_usleep (50 * 1000);
    }

    if (g_subprocess_get_identifier (proc) != NULL) {
        kill (-pid, SIGKILL);
    }
}

/* Fills the buffer unless the file or the output of the helper ends. */
static gboolean
read_piece (GInputStream  *stream,
            guint8        *buffer,
            gsize          size,
            gsize         *bytes_read,
            GCancellable  *cancellable,
            GError       **error)
{
    GPollFD fds[2];
    gint n_fds = 1;

    if (!G_IS_UNIX_INPUT_STREAM (stream)) {
        return g_input_stream_read_all (stream, buffer, size, bytes_read, cancellable, error);
    }

    *bytes_read = 0;

    fds[0].fd = g_unix_input_stream_get_fd (G_UNIX_INPUT_STREAM (stream));
    fds[0].events = G_IO_IN;
    if (g_cancellable_make_pollfd (cancellable, &fds[1])) {
        n_fds++;
    }

    while (*bytes_read < size) {
        gssize n = -1;

        fds[0].revents = fds[1].revents = 0;

        if (g_poll (fds, n_fds, HELPER_TIMEOUT_MS) == 0) {
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "The search helper stopped responding");
        } else {
            n = g_input_stream_read (stream, buffer + *bytes_read, size - *bytes_read, cancellable, error);
        }

        if (n <= 0) {
            size = n < 0 ? 0 : size;
            break;
        }

        *bytes_read += n;
    }

    if (n_fds > 1) {
        g_cancellable_release_fd (cancellable);
    }

    return size > 0;
}

static GInputStream *
get_stream_from_helper (SearchHelper *helper,
                        GFile        *file,
                        GSubprocess **proc,
                        GError      **error)
{
    GSubprocess *helper_proc;
    GSubprocessLauncher *launcher;
    GSubprocessFlags flags;
    GInputStream *stream;
    GString *command_line;
    gchar **argv;
    gchar *ptr, *path, *quoted;

    path = g_file_get_path (file);
    quoted = g_shell_quote (path);
    g_free (path);

    command_line = g_string_new (helper->exec_format);

    ptr = g_strstr_len (command_line->str, -1, "%s");
    if (ptr != NULL) {
        g_string_erase (command_line, ptr - command_line->str, 2);
        g_string_insert (command_line, ptr - command_line->str, quoted);
    } else {
        g_set_error (error, G_SHELL_ERROR, G_SHELL_ERROR_FAILED,
                     "Search helper exec field missing %%s needed to insert file path - '%s'", command_line->str);
        g_string_free (command_line, TRUE);
        g_free (quoted);
        return NULL;
    }

    if (!g_shell_parse_argv (command_line->str,
                             NULL,
                             &argv,
                             error)) {
        g_string_free (command_line, TRUE);
        g_free (quoted);
        return NULL;
    }

    flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE;

    if (!DEBUGGING) {
        flags |= G_SUBPROCESS_FLAGS_STDERR_SILENCE;
    }

    launcher = g_subprocess_launcher_new (flags);
    g_subprocess_launcher_set_child_setup (launcher, helper_child_setup, NULL, NULL);
    helper_proc = g_subprocess_launcher_spawnv (launcher, (const gchar * const *) argv, error);
    g_object_unref (launcher);

    stream = NULL;

    if (helper_proc != NULL) {
        stream = g_subprocess_get_stdout_pipe (helper_proc);
        *proc = helper_proc;
    }

    g_strfreev (argv);
    g_free (quoted);
    g_string_free (command_line, TRUE);

    return stream;
}

static gchar *
create_snippet (GMatchInfo  *match_info,
                const gchar *contents)
{
    GString *marked_up;
    const gchar *start, *end, *snippet_start, *snippet_end;
    gint start_bytes, end_bytes, i;

    if (!g_match_info_fetch_pos (match_info, 0, &start_bytes, &end_bytes) || start_bytes < 0) {
        return NULL;
    }

    start = snippet_start = contents + start_bytes;
    end = snippet_end = contents + end_bytes;

    // Extend the snippet forwards and back a bit to give context.
    for (i = 0; i < SNIPPET_EXTEND_SIZE && snippet_start > contents; i++) {
        snippet_start = g_utf8_prev_char (snippet_start);
    }

    for (i = 0; i < SNIPPET_EXTEND_SIZE && *snippet_end != '\0'; i++) {
        snippet_end = g_utf8_next_char (snippet_end);
    }

    g_autofree gchar *before = g_markup_escape_text (snippet_start, start - snippet_start);
    g_autofree gchar *match = g_markup_escape_text (start, end - start);
    g_autofree gchar *after = g_markup_escape_text (end, snippet_end - end);

    marked_up = g_string_new (NULL);
    g_string_append_printf (marked_up, "%s<b>%s</b>%s", before, match, after);

    return g_string_free (marked_up, FALSE);
}

typedef enum {
    TEXT_ENCODING_UNKNOWN,
    TEXT_ENCODING_UTF8,
    TEXT_ENCODING_UTF16_LE,
    TEXT_ENCODING_UTF16_BE
} TextEncoding;

/* Turns the bytes of a file into searchable text, piece by piece. */
typedef struct {
    TextEncoding encoding;
    GString *text;
    gchar line_break; /* first character of an unfinished run of line breaks */
    gboolean line_break_run;
} TextDecoder;

static void
text_decoder_flush_line_break (TextDecoder *decoder)
{
    if (decoder->line_break != '\0') {
        g_string_append_c (decoder->text, decoder->line_break_run ? '\n' : decoder->line_break);
        decoder->line_break = '\0';
        decoder->line_break_run = FALSE;
    }
}

/* Appends valid UTF-8, with several line breaks in a row reduced to one. */
static void
text_decoder_append (TextDecoder *decoder,
                     const gchar *text,
                     gsize        length)
{
    const gchar *end = text + length;

    while (text < end) {
        gsize n;

        for (n = 0; text + n < end && text[n] != '\n' && text[n] != '\r'; n++);

        if (n > 0) {
            text_decoder_flush_line_break (decoder);
            g_string_append_len (decoder->text, text, n);
            text += n;
        } else {
            if (decoder->line_break != '\0') {
                decoder->line_break_run = TRUE;
            } else {
                decoder->line_break = *text;
            }
            text++;
        }
    }
}

static void
text_decoder_append_unichar (TextDecoder *decoder,
                             gunichar     c)
{
    gchar utf8[6];

    /* The text is a C string, so it can't contain NUL. */
    if (c == 0) {
        c = ' ';
    } else if (!g_unichar_validate (c)) {
        c = 0xFFFD;
    }

    text_decoder_append (decoder, utf8, g_unichar_to_utf8 (c, utf8));
}

/* Returns how many bytes were used. Unless it's the end of the file, a
 * character that is cut off is left for the next time. */
static gsize
text_decoder_feed (TextDecoder  *decoder,
                   const guint8 *bytes,
                   gsize         length,
                   gboolean      at_end)
{
    gsize pos = 0;

    if (decoder->encoding == TEXT_ENCODING_UNKNOWN) {
        decoder->encoding = TEXT_ENCODING_UTF8;

        if (length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
            decoder->encoding = TEXT_ENCODING_UTF16_LE;
            pos = 2;
        } else if (length >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
            decoder->encoding = TEXT_ENCODING_UTF16_BE;
            pos = 2;
        } else if (length >= 3 && memcmp (bytes, "\xEF\xBB\xBF", 3) == 0) {
            pos = 3;
        }
    }

    if (decoder->encoding == TEXT_ENCODING_UTF8) {
        while (pos < length) {
            const gchar *start = (const gchar *) bytes + pos;
            const gchar *invalid;

            g_utf8_validate_len (start, length - pos, &invalid);
            text_decoder_append (decoder, start, invalid - start);
            pos += invalid - start;

            if (pos < length) {
                if (!at_end && bytes[pos] != 0 &&
                    g_utf8_get_char_validated (invalid, length - pos) == (gunichar) -2) {
                    break;
                }

                text_decoder_append_unichar (decoder, bytes[pos] == 0 ? 0 : 0xFFFD);
                pos++;
            }
        }
    } else {
        gint high = decoder->encoding == TEXT_ENCODING_UTF16_BE ? 0 : 1;

        while (pos + 1 < length) {
            gunichar c = bytes[pos + high] << 8 | bytes[pos + 1 - high];
            gsize used = 2;

            if (c >= 0xD800 && c < 0xDC00) {
                if (pos + 3 < length) {
                    gunichar low = bytes[pos + 2 + high] << 8 | bytes[pos + 3 - high];

                    if (low >= 0xDC00 && low < 0xE000) {
                        c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                        used = 4;
                    }
                } else if (!at_end) {
                    break;
                }
            }

            text_decoder_append_unichar (decoder, c);
            pos += used;
        }

        if (at_end) {
            pos = length;
        }
    }

    if (at_end) {
        text_decoder_flush_line_break (decoder);
    }

    return pos;
}

static gsize
utf8_boundary_before (const gchar *text,
                      gsize        pos)
{
    while (pos > 0 && (text[pos] & 0xC0) == 0x80) {
        pos--;
    }

    return pos;
}

static FileSearchResult *
search_stream (SearchThreadData *data,
               GFile            *file,
               GInputStream     *stream,
               gboolean         *reached_end,
               GError          **error)
{
    TextDecoder decoder = { TEXT_ENCODING_UNKNOWN, g_string_new (NULL), '\0', FALSE };
    FileSearchResult *fsr = NULL;
    g_autofree guint8 *buffer = g_malloc (CONTENT_CHUNK_SIZE);
    gsize pending = 0, search_from = 0;
    gboolean at_end = FALSE, done = FALSE;

    while (!done && !at_end) {
        GMatchInfo *match_info;
        GString *text = decoder.text;
        gsize length, limit, used, keep_from;

        if (!read_piece (stream, buffer + pending, CONTENT_CHUNK_SIZE - pending,
                         &length, data->cancellable, error)) {
            break;
        }

        at_end = length < CONTENT_CHUNK_SIZE - pending;
        length += pending;
        used = text_decoder_feed (&decoder, buffer, length, at_end);
        pending = length - used;
        memmove (buffer, buffer + used, pending);

        /* Leave matches near the end for the next round, they may go on there. */
        limit = text->len;
        if (!at_end) {
            limit = text->len > CONTENT_OVERLAP_SIZE ?
                    utf8_boundary_before (text->str, text->len - CONTENT_OVERLAP_SIZE) : 0;
        }

        if (search_from <= limit) {
            gsize next_from = limit;

            g_regex_match_full (data->content_re, text->str, text->len, search_from, 0, &match_info, error);

            while (g_match_info_matches (match_info) && !g_cancellable_is_cancelled (data->cancellable)) {
                gint start, end;

                g_match_info_fetch_pos (match_info, 0, &start, &end);
                if ((gsize) start >= limit && !at_end) {
                    break;
                }

                if (fsr == NULL) {
                    fsr = file_search_result_new (g_file_get_uri (file), create_snippet (match_info, text->str));
                }

                if (!data->count_hits) {
                    done = TRUE;
                    break;
                }

                file_search_result_add_hit (fsr);
                next_from = MAX (limit, (gsize) end);

                if (!g_match_info_next (match_info, error)) {
                    break;
                }
            }

            g_match_info_unref (match_info);
            search_from = next_from;
        }

        if (*error != NULL || g_cancellable_is_cancelled (data->cancellable)) {
            break;
        }

        /* Keep some of the text already searched, for the snippet and for
         * patterns that look at what comes before. */
        keep_from = search_from > CONTENT_LOOKBEHIND_SIZE ?
                    utf8_boundary_before (text->str, search_from - CONTENT_LOOKBEHIND_SIZE) : 0;
        g_string_erase (text, 0, keep_from);
        search_from -= keep_from;
    }

    g_string_free (decoder.text, TRUE);
    *reached_end = at_end;

    return fsr;
}

/* Returns FALSE if the helper turned out not to work at all. */
static gboolean
search_for_content_hits (SearchThreadData *data,
                         GFile            *file,
                         SearchHelper     *helper)
{
    GSubprocess *helper_proc = NULL;
    GInputStream *stream;
    GError *error = NULL;
    FileSearchResult *fsr = NULL;
    gboolean reached_end = FALSE;
    gboolean can_start = TRUE;

    if (helper != NULL) {
        stream = get_stream_from_helper (helper, file, &helper_proc, &error);
        if (stream == NULL) {
            g_atomic_int_set (&helper->cannot_start, TRUE);
            can_start = FALSE;
        }
    } else {
        // text/plain
        stream = G_INPUT_STREAM (g_file_read (file, data->cancellable, &error));
    }

    if (stream != NULL) {
        fsr = search_stream (data, file, stream, &reached_end, &error);
        g_input_stream_close (stream, NULL, NULL);
    }

    // GSubprocess owns the input stream for its STDOUT, but we own it for the text/plain stream.
    if (helper_proc != NULL) {
        if (!reached_end) {
            stop_helper (helper_proc);
        }
        g_subprocess_wait (helper_proc, NULL, NULL);

        if (g_subprocess_get_if_exited (helper_proc) &&
            g_subprocess_get_exit_status (helper_proc) == HELPER_EXIT_CANNOT_START) {
            g_warning ("Search helper '%s' can't run, it probably misses a library or module it needs. "
                       "Not using it any more.", helper->filename);
            g_atomic_int_set (&helper->cannot_start, TRUE);
            can_start = FALSE;
        }
        g_object_unref (helper_proc);
    } else {
        g_clear_object (&stream);
    }

    if (error != NULL) {
        if (!g_cancellable_is_cancelled (data->cancellable)) {
            g_autofree gchar *uri = g_file_get_uri (file);
            g_warning ("Could not search the contents of '%s': %s", uri, error->message);
        }
        g_error_free (error);
    }

    if (fsr != NULL) {
        g_mutex_lock (&data->hit_list_lock);
        data->hit_list = g_list_prepend (data->hit_list, fsr);
        g_mutex_unlock (&data->hit_list_lock);
    }

    return can_start;
}

static gboolean
hash_func_check_skip_file (gpointer key,
                           gpointer value,
                           gpointer user_data)
{
    const gchar *entry = key;
    const gchar *path = user_data;

    /* Check the absolute path prefix for skip entries like '/proc' */
    if (path_is_in_folder (path, entry)) {
        return TRUE;
    }

    return FALSE;
}

static gboolean
hash_func_check_skip_dir (gpointer key,
                          gpointer value,
                          gpointer user_data)
{
    const gchar *entry = key;
    const gchar *path = user_data;

    /* Check the absolute path prefix for skip entries like '/proc' */
    if (path_is_in_folder (path, entry)) {
        return TRUE;
    }

    /* Check the basename for non-absolute file/folder names */
    g_autofree gchar *basename = g_path_get_basename (path);
    if (g_strcmp0 (entry, basename) == 0) {
        return TRUE;
    }

    return FALSE;
}

static gboolean
should_skip_child (SearchThreadData *data, GFileInfo *info, GFile *file, gboolean is_dir)
{
    const gchar *path = g_file_peek_path (file);
    g_autofree gchar *resolved_path = NULL;

    if (path == NULL) {
        /* No local path, as in the trash or admin: only folder names can be
         * checked. Links aren't followed, their target is unknown. */
        g_autofree gchar *basename = g_file_get_basename (file);

        return g_file_info_get_attribute_boolean (info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
               g_hash_table_contains (data->skip_folders, basename);
    }

    resolved_path = realpath (path, NULL);

    DEBUG ("Skip check: '%s' realpath is '%s'", path, resolved_path);

    if (resolved_path != NULL) {
        GHRFunc func = is_dir ? hash_func_check_skip_dir : hash_func_check_skip_file;
        if (!g_hash_table_find (data->skip_folders, func, resolved_path)) {
            return FALSE;
        }
    }

    DEBUG ("Skip check: skipping '%s' because realpath is invalid or skipped", path);

    return TRUE;
}

/* A helper made for exactly this type is preferred to one for a more general
 * type, then the priority decides, then the one loaded last. */
static SearchHelper *
find_helper_for_content_type (const gchar *content_type)
{
    GHashTableIter iter;
    gpointer key, value;
    SearchHelper *best = NULL;
    gboolean best_exact = FALSE;

    g_hash_table_iter_init (&iter, search_helpers);

    while (g_hash_table_iter_next (&iter, &key, &value)) {
        gboolean exact;
        GList *l;

        if (!g_content_type_is_mime_type (content_type, key)) {
            continue;
        }

        exact = g_content_type_equals (content_type, key);

        for (l = value; l != NULL; l = l->next) {
            SearchHelper *helper = l->data;

            if (g_atomic_int_get (&helper->cannot_start)) {
                continue;
            }

            if (best == NULL ||
                exact > best_exact ||
                (exact == best_exact &&
                 (helper->priority > best->priority ||
                  (helper->priority == best->priority && helper->index > best->index)))) {
                best = helper;
                best_exact = exact;
            }
        }
    }

    return best;
}

static void
visit_directory (GFile *dir, SearchThreadData *data)
{
	GFileEnumerator *enumerator;
	GFileInfo *info;
    GFile *child;
	const char *display_name;
	char *normalized;
	gboolean hit, is_dir, skip_child;

    const gchar *attrs;

    if (data->content_re)
        attrs = STD_ATTRIBUTES "," CONTENT_SEARCH_ATTRIBUTES;
    else
        attrs = STD_ATTRIBUTES;

    enumerator = g_file_enumerate_children (dir,
                                            attrs,
                                            0, data->cancellable, NULL);

	if (enumerator == NULL) {
		return;
	}

	while ((info = g_file_enumerator_next_file (enumerator, data->cancellable, NULL)) != NULL) {
		if (g_file_info_get_attribute_boolean (info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN) && !data->show_hidden) {
			goto next;
		}

		display_name = g_file_info_get_display_name (info);
		if (display_name == NULL) {
			goto next;
		}

		normalized = g_utf8_normalize (display_name, -1, G_NORMALIZE_NFC);

        if (data->file_use_regex) {
            hit = g_regex_match (data->filename_re, normalized, 0, NULL);
        } else {
            gchar *cased;

            if (!data->file_case_sensitive) {
                cased = g_utf8_strdown (normalized, -1);
            } else {
                cased = g_strdup (normalized);
            }

            gchar *cased_reversed = g_utf8_strreverse (cased, -1);
            gsize len = strlen (cased);

            hit = TRUE;
            for (GList *l = data->filename_glob_patterns; l != NULL; l = l->next) {
                GPatternSpec *pattern = l->data;
                if (!g_pattern_spec_match (pattern, len, cased, cased_reversed)) {
                    hit = FALSE;
                    break;
                }
            }

            g_free (cased);
            g_free (cased_reversed);
        }

        g_free (normalized);

        child = g_file_get_child (dir, g_file_info_get_name (info));
        is_dir = g_file_info_get_file_type (info) == G_FILE_TYPE_DIRECTORY;

        /* Long explanation, to preserve intent in the future ...
         *
         * For normal files, links can appear in a simple filename search, so we allow it as a
         * 'hit'. But we avoid following the link if its realpath takes us into a skipped folder
         * (unless it's an ancestor of our starting folder - determined in search_thread_data_new ()).
         * For directories, we check base names in addition to the realpath check, and don't
         * queue them.

         * Example:
         *  test-folder:
         *     - aaa
         *     - bbb
         *     - ccc
         *     - cccdir/aaachild
         *     - aaadir
         *     - aaadirlink -> /run/usr/1000
         *     - aaalink -> /proc/self/pagemap
         *
         * Starting the search in test-folder:
         * - recursive filename search for 'aaa' returns 'aaa', 'aaadir', 'aaadirlink', 'aaalink', 'aaachild'
         * - content search * files for 'aaa': searches 'aaa', 'bbb', 'ccc', 'aaachild'
         *
         * Adding 'ccc' to the skip list:
         * - recursive filename search no longer finds 'aaachild'
         * Entering 'ccc':
         * - recursive filename search for 'aaa' finds 'aaachild' (a skip entry is ignored if we're in that directory or one of its descendants.)
         */
        skip_child = FALSE;
        if ((is_dir && data->recurse) ||
            (hit && data->content_re && data->location_supports_content_search)) {
            skip_child = should_skip_child (data, info, child, is_dir);
        }

        if (hit) {
            const gchar *content_type;

            content_type = g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE);

            if (content_type == NULL) {
                content_type = g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
            }

            if (data->content_re && data->location_supports_content_search) {
                if (!skip_child) {
                    if (DEBUGGING) {
                        g_message ("Evaluating '%s'", g_file_peek_path (child));
                    }

                    if (g_content_type_is_a (content_type, "text/plain")) {
                        search_for_content_hits (data, child, NULL);
                    } else {
                        SearchHelper *helper;

                        while ((helper = find_helper_for_content_type (content_type)) != NULL &&
                               !search_for_content_hits (data, child, helper));
                    }
                }
            } else {
                FileSearchResult *fsr = NULL;

                fsr = file_search_result_new (g_file_get_uri (child), NULL);
                g_mutex_lock (&data->hit_list_lock);
                data->hit_list = g_list_prepend (data->hit_list, fsr);
                g_mutex_unlock (&data->hit_list_lock);
            }
        }

		data->n_processed_files++;

        if (data->n_processed_files > (data->content_re ? CONTENT_SEARCH_BATCH_SIZE :
                                                        FILE_SEARCH_ONLY_BATCH_SIZE)) {
            send_batch (data);
        }

		if (is_dir && data->recurse && !skip_child) {
            gboolean visited;
            const char *id;

			id = g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_ID_FILE);
			visited = FALSE;
			if (id) {
				if (g_hash_table_lookup_extended (data->visited,
								  id, NULL, NULL)) {
					visited = TRUE;
				} else {
					g_hash_table_insert (data->visited, g_strdup (id), NULL);
				}
			}

			if (!visited) {
				g_queue_push_tail (data->directories, g_object_ref (child));
			}
		}

		g_object_unref (child);
	next:
		g_object_unref (info);
	}

	g_object_unref (enumerator);
}


static gpointer
search_thread_func (gpointer user_data)
{
	SearchThreadData *data;
	GFile *dir;
	GFileInfo *info;
	const char *id;
	data = user_data;

	/* Insert id for toplevel directory into visited */
	dir = g_queue_peek_head (data->directories);
	info = g_file_query_info (dir, G_FILE_ATTRIBUTE_ID_FILE, 0, data->cancellable, NULL);
	if (info) {
		id = g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_ID_FILE);
		if (id) {
			g_hash_table_insert (data->visited, g_strdup (id), NULL);
		}
		g_object_unref (info);
	}

    while (!data->invalid_pattern &&
           !g_cancellable_is_cancelled (data->cancellable) &&
           (dir = g_queue_pop_head (data->directories)) != NULL) {

		visit_directory (dir, data);
		g_object_unref (dir);
	}
	send_batch (data);

	g_idle_add (search_thread_done_idle, data);

	return NULL;
}

static void
nemo_search_engine_advanced_start (NemoSearchEngine *engine)
{
	NemoSearchEngineAdvanced *simple;
	SearchThreadData *data;
	GThread *thread;

	simple = NEMO_SEARCH_ENGINE_ADVANCED (engine);

	if (simple->details->active_search != NULL) {
		return;
	}

	if (simple->details->query == NULL) {
		return;
	}

	data = search_thread_data_new (simple, simple->details->query);

	thread = g_thread_new ("nemo-search-simple", search_thread_func, data);
	simple->details->active_search = data;

	g_thread_unref (thread);
}

static void
nemo_search_engine_advanced_stop (NemoSearchEngine *engine)
{
	NemoSearchEngineAdvanced *simple;

	simple = NEMO_SEARCH_ENGINE_ADVANCED (engine);

	if (simple->details->active_search != NULL) {
		g_cancellable_cancel (simple->details->active_search->cancellable);
		simple->details->active_search = NULL;
	}
}

static void
nemo_search_engine_advanced_set_query (NemoSearchEngine *engine, NemoQuery *query)
{
	NemoSearchEngineAdvanced *simple;

	simple = NEMO_SEARCH_ENGINE_ADVANCED (engine);

	if (query) {
		g_object_ref (query);
	}

	if (simple->details->query) {
		g_object_unref (simple->details->query);
	}

	simple->details->query = query;
}

static void
nemo_search_engine_advanced_class_init (NemoSearchEngineAdvancedClass *class)
{
	GObjectClass *gobject_class;
	NemoSearchEngineClass *engine_class;

	gobject_class = G_OBJECT_CLASS (class);
	gobject_class->finalize = finalize;

	engine_class = NEMO_SEARCH_ENGINE_CLASS (class);
	engine_class->set_query = nemo_search_engine_advanced_set_query;
	engine_class->start = nemo_search_engine_advanced_start;
	engine_class->stop = nemo_search_engine_advanced_stop;

	g_type_class_add_private (class, sizeof (NemoSearchEngineAdvancedDetails));
}

static void
nemo_search_engine_advanced_init (NemoSearchEngineAdvanced *engine)
{
	engine->details = G_TYPE_INSTANCE_GET_PRIVATE (engine, NEMO_TYPE_SEARCH_ENGINE_ADVANCED,
						       NemoSearchEngineAdvancedDetails);

    if (search_helpers == NULL) {
        initialize_search_helpers (engine);
    }
}

NemoSearchEngine *
nemo_search_engine_advanced_new (void)
{
	NemoSearchEngine *engine;

	engine = g_object_new (NEMO_TYPE_SEARCH_ENGINE_ADVANCED, NULL);

	return engine;
}

gboolean
nemo_search_engine_advanced_check_filename_pattern (NemoQuery   *query,
                                                    GError     **error)
{
    GRegex *regex;
    gboolean ret = FALSE;

    regex = nemo_search_engine_advanced_create_filename_regex (query, error);

    if (regex != NULL) {
        ret = TRUE;
    }
    g_clear_pointer (&regex, g_regex_unref);
    return ret;
}

gboolean
nemo_search_engine_advanced_check_content_pattern (NemoQuery *query,
                                                   GError   **error)
{
    GRegex *regex;
    gboolean ret = FALSE;

    regex = nemo_search_engine_advanced_create_content_regex (query, error);

    if (regex != NULL) {
        ret = TRUE;
    }

    g_clear_pointer (&regex, g_regex_unref);
    return ret;
}
