/* Runs without a display, except for the symlink ring. */

#include <libnemo-private/nemo-directory.h>
#include <libnemo-private/nemo-directory-notify.h>
#include <libnemo-private/nemo-directory-private.h>
#include <libnemo-private/nemo-file.h>
#include <libnemo-private/nemo-global-preferences.h>
#include <libnemo-private/nemo-search-engine-advanced.h>

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    GMainLoop *loop;
    GString *names; /* sorted, with a space after each */
    GList *found;
    gchar *snippet;
} SearchResult;

static gchar *test_dir;

static gchar *
make_file (const gchar *folder,
           const gchar *name,
           const gchar *contents,
           gssize       length)
{
    g_autofree gchar *dir = g_build_filename (test_dir, folder, NULL);
    gchar *path = g_build_filename (dir, name, NULL);

    g_assert_cmpint (g_mkdir_with_parents (dir, 0700), ==, 0);
    g_assert_true (g_file_set_contents (path, contents, length, NULL));

    return path;
}

static void
touch (const gchar *folder,
       const gchar *name)
{
    g_free (make_file (folder, name, "", 0));
}

static void
hits_added_cb (NemoSearchEngine *engine,
               GList            *hits,
               SearchResult     *result)
{
    for (GList *l = hits; l != NULL; l = l->next) {
        FileSearchResult *hit = l->data;
        g_autofree gchar *path = g_filename_from_uri (hit->uri, NULL, NULL);

        result->found = g_list_insert_sorted (result->found, g_path_get_basename (path), (GCompareFunc) strcmp);
        if (result->snippet == NULL) {
            result->snippet = g_strdup (hit->snippet);
        }
        file_search_result_free (hit);
    }
}

static gboolean
timeout_cb (gpointer user_data)
{
    g_error ("The search didn't finish");
}

/* Returns the names that were found, each followed by a space. */
static gchar *
search (const gchar *folder,
        const gchar *file_pattern,
        gboolean     file_regex,
        const gchar *content_pattern,
        gboolean     content_regex,
        gchar      **snippet)
{
    g_autofree gchar *dir = g_build_filename (test_dir, folder, NULL);
    g_autofree gchar *uri = g_filename_to_uri (dir, NULL, NULL);
    SearchResult result = { 0 };
    NemoQuery *query = nemo_query_new ();
    NemoSearchEngine *engine = nemo_search_engine_advanced_new ();
    guint timeout_id;

    nemo_query_set_location (query, uri);
    nemo_query_set_recurse (query, TRUE);
    nemo_query_set_file_pattern (query, file_pattern);
    nemo_query_set_use_file_regex (query, file_regex);
    nemo_query_set_content_pattern (query, content_pattern);
    nemo_query_set_use_content_regex (query, content_regex);

    result.loop = g_main_loop_new (NULL, FALSE);
    result.names = g_string_new (NULL);
    g_signal_connect (engine, "hits-added", G_CALLBACK (hits_added_cb), &result);
    g_signal_connect_swapped (engine, "finished", G_CALLBACK (g_main_loop_quit), result.loop);
    nemo_search_engine_set_query (engine, query);
    nemo_search_engine_start (engine);
    timeout_id = g_timeout_add_seconds (20, timeout_cb, NULL);
    g_main_loop_run (result.loop);
    g_source_remove (timeout_id);

    for (GList *l = result.found; l != NULL; l = l->next) {
        g_string_append_printf (result.names, "%s ", (gchar *) l->data);
    }

    if (snippet != NULL) {
        *snippet = result.snippet;
    } else {
        g_free (result.snippet);
    }

    g_list_free_full (result.found, g_free);
    g_main_loop_unref (result.loop);
    g_object_unref (engine);
    g_object_unref (query);

    return g_string_free (result.names, FALSE);
}

static void
assert_found (const gchar *folder,
              const gchar *pattern,
              gboolean     regex,
              const gchar *expected)
{
    g_autofree gchar *found = search (folder, pattern, regex, NULL, FALSE, NULL);

    g_assert_cmpstr (found, ==, expected);
}

static void
assert_contents_found (const gchar *folder,
                       const gchar *pattern,
                       const gchar *expected)
{
    g_autofree gchar *found = search (folder, "*", FALSE, pattern, TRUE, NULL);

    g_assert_cmpstr (found, ==, expected);
}

static void
test_accented_letters (void)
{
    touch ("accents", "kota.txt");
    touch ("accents", "kotę.txt");
    touch ("accents", "psie\xCC\xA8.txt"); /* ę as e and an accent */
    touch ("accents", "zebra.txt");

    assert_found ("accents", "kot?.txt", FALSE, "kota.txt kotę.txt ");
    assert_found ("accents", "KOTĘ", FALSE, "kotę.txt ");
    assert_found ("accents", "^kot.\\.txt$", TRUE, "kota.txt kotę.txt ");
    assert_found ("accents", "[ęż]", TRUE, "kotę.txt psie\xCC\xA8.txt ");
}

static void
test_invalid_regex (void)
{
    g_free (make_file ("invalid", "a.txt", "text", -1));

    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "Filename pattern is invalid*");
    assert_found ("invalid", "*.txt", TRUE, "");
    g_test_assert_expected_messages ();

    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "Content pattern is invalid*");
    assert_contents_found ("invalid", "te(", "");
    g_test_assert_expected_messages ();
}

static void
test_skip_folders (void)
{
    g_autofree gchar *work = g_build_filename (test_dir, "skip", "Work", NULL);
    const gchar *skip[] = { work, "cache", NULL };

    touch ("skip/Work/a", "hit1");
    touch ("skip/Workshop/a", "hit2");
    touch ("skip/other/cache", "hit3");
    touch ("skip/other/cached", "hit4");

    g_settings_set_strv (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_SKIP_FOLDERS, skip);
    assert_found ("skip", "hit?", FALSE, "hit2 hit4 ");
    assert_found ("skip/Work", "hit?", FALSE, "hit1 ");
    g_settings_reset (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_SKIP_FOLDERS);
}

static void
test_content_encodings (void)
{
    g_autofree gchar *snippet = NULL;
    g_autofree gchar *found = NULL;

    g_free (make_file ("encodings", "le.txt", "\xFF\xFEn\0e\0e\0d\0l\0e\0 \0\x42\x01", 18));
    g_free (make_file ("encodings", "be.txt", "\xFE\xFF\0n\0e\0e\0d\0l\0e\0 \x01\x42", 18));
    g_free (make_file ("encodings", "nul.txt", "before\0needle ł", 16));

    assert_contents_found ("encodings", "needle ł$", "be.txt le.txt nul.txt ");

    g_free (make_file ("markup", "a.html", "x & <b>", -1));
    found = search ("markup", "*", FALSE, "<b", FALSE, &snippet);
    g_assert_cmpstr (snippet, ==, "x &amp; <b>&lt;b</b>&gt;");
}

/* Matches on and around the places where a big file is cut. */
static void
test_content_in_big_file (void)
{
    const gint positions[] = { 0, 983030, 983040, 1048570, 1048576, 2097140 };
    const gchar *columns[] = { "search_result_count", NULL };

    for (guint i = 0; i < G_N_ELEMENTS (positions); i++) {
        g_autofree gchar *folder = g_strdup_printf ("big%u", i);
        g_autofree gchar *contents = g_strnfill (2200000, 'a');

        memcpy (contents + positions[i], "\nżółw\r\n\r\nend", 15);
        g_free (make_file (folder, "big.txt", contents, 2200000));

        for (gint count = 0; count < 2; count++) {
            if (count) {
                g_settings_set_strv (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_VISIBLE_COLUMNS, columns);
            }
            assert_contents_found (folder, "^żółw\nenda", "big.txt ");
            assert_contents_found (folder, "^aend", "");
        }
        g_settings_reset (nemo_search_preferences, NEMO_PREFERENCES_SEARCH_VISIBLE_COLUMNS);
    }
}

static void
make_helper (const gchar *name,
             const gchar *script,
             gint         priority)
{
    g_autofree gchar *program = make_file ("bin", name, script, -1);
    g_autofree gchar *file_name = g_strconcat (name, ".nemo_search_helper", NULL);
    g_autofree gchar *definition = NULL;

    g_assert_cmpint (g_chmod (program, 0700), ==, 0);
    definition = g_strdup_printf ("[Nemo Search Helper]\nTryExec=%s;\nExec=%s %%s\n"
                                  "MimeType=application/epub+zip;\nPriority=%d\n",
                                  program, program, priority);
    g_free (make_file ("data/aronnax/search-helpers", file_name, definition, -1));
}

static void
test_helper_choice (void)
{
    g_free (make_file ("helpers", "book.epub", "x", -1));
    make_helper ("low", "#!/bin/sh\necho low\n", 1000);
    make_helper ("high", "#!/bin/sh\necho high\n", 2000);
    make_helper ("broken", "#!/bin/sh\nexit 127\n", 3000);
    free_search_helpers ();

    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "*broken.nemo_search_helper*can't run*");
    assert_contents_found ("helpers", "high", "book.epub ");
    g_test_assert_expected_messages ();
    assert_contents_found ("helpers", "low", "");
}

static void
add_change (GList       **files,
            const gchar  *folder,
            const gchar  *name)
{
    *files = g_list_prepend (*files, g_file_new_build_filename (test_dir, folder, name, NULL));
}

static void
test_symlink_ring (void)
{
    g_autofree gchar *folder = g_build_filename (test_dir, "ring", NULL);
    g_autofree gchar *uri = g_filename_to_uri (folder, NULL, NULL);
    const gchar *names[] = { ".a", ".b", ".c" };
    NemoDirectory *directory;
    GMainLoop *loop = g_main_loop_new (NULL, FALSE);
    GList *files = NULL;
    static gint client;

    if (!gtk_init_check (NULL, NULL)) {
        g_test_skip ("NemoFile needs a display");
        g_main_loop_unref (loop);
        return;
    }

    g_assert_cmpint (g_mkdir (folder, 0700), ==, 0);
    for (gint i = 0; i < 3; i++) {
        g_autofree gchar *path = g_build_filename (folder, names[i], NULL);

        g_assert_cmpint (symlink (names[(i + 1) % 3], path), ==, 0);
        add_change (&files, "ring", names[i]);
    }

    directory = nemo_directory_get_by_uri (uri);
    g_signal_connect_swapped (directory, "done_loading", G_CALLBACK (g_main_loop_quit), loop);
    nemo_directory_file_monitor_add (directory, &client, TRUE, NEMO_FILE_ATTRIBUTE_INFO, NULL, NULL);
    g_main_loop_run (loop);

    /* Used to recurse until the stack was full. */
    nemo_directory_notify_files_changed (files);

    nemo_directory_file_monitor_remove (directory, &client);
    nemo_directory_unref (directory);
    g_list_free_full (files, g_object_unref);
    g_main_loop_unref (loop);
}

static void
set_up_environment (void)
{
    g_autofree gchar *data = g_build_filename (test_dir, "data", NULL);
    g_autofree gchar *command = g_strdup_printf ("glib-compile-schemas --targetdir='%s' '%s'", test_dir, SCHEMA_DIR);
    gint status;

    g_assert_true (g_spawn_command_line_sync (command, NULL, NULL, &status, NULL) && status == 0);
    g_setenv ("GSETTINGS_SCHEMA_DIR", test_dir, TRUE);
    g_setenv ("GSETTINGS_BACKEND", "memory", TRUE);
    g_setenv ("GIO_USE_VFS", "local", TRUE);
    g_setenv ("XDG_DATA_HOME", data, TRUE);
}

int
main (int argc, char **argv)
{
    g_autofree gchar *clean_up = NULL;
    int result;

    test_dir = g_dir_make_tmp ("aronnax-test-XXXXXX", NULL);
    g_assert_nonnull (test_dir);
    set_up_environment ();

    g_test_init (&argc, &argv, NULL);
    nemo_global_preferences_init ();

    g_test_add_func ("/search/accented-letters", test_accented_letters);
    g_test_add_func ("/search/invalid-regex", test_invalid_regex);
    g_test_add_func ("/search/skip-folders", test_skip_folders);
    g_test_add_func ("/search/content/encodings", test_content_encodings);
    g_test_add_func ("/search/content/big-file", test_content_in_big_file);
    g_test_add_func ("/search/helper-choice", test_helper_choice);
    g_test_add_func ("/file/symlink-ring", test_symlink_ring);

    result = g_test_run ();

    clean_up = g_strdup_printf ("rm -rf '%s'", test_dir);
    g_spawn_command_line_sync (clean_up, NULL, NULL, NULL, NULL);
    g_free (test_dir);

    return result;
}
