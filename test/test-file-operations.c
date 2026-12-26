/* Runs real file operations on a scratch directory, without a display.
 *
 * nemo-file-operations.c is included rather than linked, so that its dialogs
 * can be answered here instead of being shown. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <config.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <sys/resource.h>

static gboolean test_send_to_mainloop (GIOSchedulerJob *job,
                                       GSourceFunc      func,
                                       gpointer         user_data,
                                       GDestroyNotify   notify);

static int test_syncfs (int fd);
static int test_fsync (int fd);

#define g_io_scheduler_job_send_to_mainloop test_send_to_mainloop
#define syncfs test_syncfs
#define fsync test_fsync
#include "../libnemo-private/nemo-file-operations.c"
#undef syncfs
#undef fsync
#undef g_io_scheduler_job_send_to_mainloop

#include <libnemo-private/nemo-progress-info-manager.h>

static char *scratch;
static GObject *progress_manager;

/* How the dialogs are answered, and how many there were */
static int conflict_answer;
static const char *conflict_name;
static const char *error_answer;
static gboolean replace_after_rename;
static int n_conflicts;
/* Shell commands run by a program that uses the files at the same time */
static const char *during_sync;
static const char *during_dialog;
static char *sh (const char *command);
static int n_errors;

static gboolean
test_send_to_mainloop (GIOSchedulerJob *job,
                       GSourceFunc      func,
                       gpointer         user_data,
                       GDestroyNotify   notify)
{
    if (func == do_run_conflict_dialog) {
        ConflictDialogData *data = user_data;

        g_assert_cmpint (++n_conflicts, <, 20);
        if (during_dialog != NULL) {
            g_free (sh (during_dialog));
        }
        data->resp_data->id = conflict_answer;
        data->resp_data->new_name = g_strdup (conflict_name);
        /* A refused name is asked for again */
        if (conflict_answer == CONFLICT_RESPONSE_RENAME) {
            conflict_answer = replace_after_rename ? CONFLICT_RESPONSE_REPLACE : CONFLICT_RESPONSE_SKIP;
        }
        return FALSE;
    }

    if (func == do_run_simple_dialog) {
        RunSimpleDialogData *data = user_data;

        g_test_message ("dialog: %s %s %s", data->primary_text, data->secondary_text, data->details_text);
        n_errors++;
        for (data->result = 0; data->button_titles[data->result] != NULL; data->result++) {
            if (g_strcmp0 (data->button_titles[data->result], error_answer) == 0) {
                return FALSE;
            }
        }
        data->result = 0;
        return FALSE;
    }

    return g_io_scheduler_job_send_to_mainloop (job, func, user_data, notify);
}

/* What the disk does, and what the source folder had at that time */
static int sync_errno;
static int n_syncs;
static int n_unsynced;

static int
test_syncfs (int fd)
{
    g_autofree char *dir = g_build_filename (scratch, "src", NULL);
    g_autoptr (GDir) unsynced = g_dir_open (dir, 0, NULL);

    n_syncs++;
    if (during_sync != NULL) {
        g_free (sh (during_sync));
    }
    while (g_dir_read_name (unsynced) != NULL) {
        n_unsynced++;
    }
    errno = sync_errno;
    return sync_errno == 0 ? syncfs (fd) : -1;
}

static int fsync_errno;

static int
test_fsync (int fd)
{
    errno = fsync_errno;
    return fsync_errno == 0 ? fsync (fd) : -1;
}

static gboolean
timed_out (gpointer data)
{
    g_error ("Timed out waiting for a file operation");
    return FALSE;
}

/* Runs the main loop until every operation has finished */
static void
run_operations (void)
{
    guint timeout = g_timeout_add_seconds (30, timed_out, NULL);
    gint64 quiet_since = g_get_monotonic_time ();

    while (g_get_monotonic_time () - quiet_since < 100 * 1000) {
        if (g_main_context_iteration (NULL, FALSE) ||
            nemo_progress_info_manager_get_all_infos (NEMO_PROGRESS_INFO_MANAGER (progress_manager)) != NULL) {
            quiet_since = g_get_monotonic_time ();
        }
        g_usleep (500);
    }
    g_source_remove (timeout);
}

static void
undo (void)
{
    g_assert_cmpint (nemo_file_undo_manager_get_state (), ==, NEMO_FILE_UNDO_MANAGER_STATE_UNDO);
    nemo_file_undo_manager_undo (NULL);
    /* Some of it is done in a thread, which nothing else tells about */
    while (nemo_file_undo_manager_get_state () == NEMO_FILE_UNDO_MANAGER_STATE_NONE) {
        run_operations ();
    }
}

static void
redo (void)
{
    g_assert_cmpint (nemo_file_undo_manager_get_state (), ==, NEMO_FILE_UNDO_MANAGER_STATE_REDO);
    nemo_file_undo_manager_redo (NULL);
    run_operations ();
}

/* Runs a shell command in the scratch directory and returns its output */
static char *
sh (const char *command)
{
    g_autofree char *line = g_strdup_printf ("cd '%s' && { %s; }", scratch, command);
    const char *argv[] = { "sh", "-c", line, NULL };
    g_autoptr (GError) error = NULL;
    char *out = NULL;

    g_spawn_sync (NULL, (char **) argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, NULL, NULL, &error);
    g_assert_no_error (error);
    return g_strchomp (out);
}

static GFile *
file (const char *path)
{
    return g_file_new_build_filename (scratch, path, NULL);
}

/* Arguments of the operations, freed by the next start() */
static GSList *arguments;

static GFile *
folder (const char *path)
{
    GFile *location = g_path_is_absolute (path) ? g_file_new_for_path (path) : file (path);

    arguments = g_slist_prepend (arguments, g_list_prepend (NULL, location));
    return location;
}

static void
free_file_list (gpointer list)
{
    g_list_free_full (list, g_object_unref);
}

static GList *
files (const char *first, ...)
{
    GList *list = NULL;
    const char *path;
    va_list args;

    va_start (args, first);
    for (path = first; path != NULL; path = va_arg (args, const char *)) {
        list = g_list_append (list, file (path));
    }
    va_end (args);
    arguments = g_slist_prepend (arguments, list);
    return list;
}

/* Everything below a directory, links marked with '@' */
static void
assert_tree (const char *dir, const char *expected)
{
    g_autofree char *command = g_strdup_printf ("cd '%s' && find . -mindepth 1 -type l -printf '%%P@\\n' -o -mindepth 1 -printf '%%P\\n' "
                                                "| LC_ALL=C sort | tr '\\n' ' '", dir);
    g_autofree char *tree = sh (command);

    g_assert_cmpstr (tree, ==, expected);
}

static void
assert_contents (const char *path, const char *expected)
{
    g_autofree char *full = g_build_filename (scratch, path, NULL);
    g_autofree char *contents = NULL;

    g_assert_true (g_file_get_contents (full, &contents, NULL, NULL));
    g_assert_cmpstr (contents, ==, expected);
}

static void
start (const char *setup)
{
    g_slist_free_full (g_steal_pointer (&arguments), free_file_list);
    g_free (sh ("chmod -R u+rwx . && rm -rf ./* .Trash* && mkdir src dst"));
    g_free (sh (setup));
    conflict_answer = CONFLICT_RESPONSE_REPLACE;
    conflict_name = NULL;
    replace_after_rename = FALSE;
    error_answer = SKIP;
    n_conflicts = n_errors = 0;
    sync_errno = n_syncs = n_unsynced = fsync_errno = 0;
    during_sync = during_dialog = NULL;
    nemo_file_undo_manager_set_action (NULL);
}

static void
test_replace_folder_keeps_link_target (void)
{
    int i;

    for (i = 0; i < 2; i++) {
        start ("echo f > src/x; mkdir -p dst/x/sub real; echo precious > real/precious; "
               "ln -s ../../real dst/x/link; echo old > dst/x/sub/old");
        (i == 0 ? nemo_file_operations_copy : nemo_file_operations_move) (files ("src/x", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        assert_contents ("real/precious", "precious\n");
        assert_contents ("dst/x", "f\n");
        g_assert_cmpint (n_errors, ==, 0);
    }
}

static void
test_rename_to_path (void)
{
    const char *names[] = { "/abs", "sub/name", "..", "" };
    guint i;

    for (i = 0; i < 2 * G_N_ELEMENTS (names); i++) {
        start ("echo new > src/f; mkdir dst/sub; echo old > dst/f");
        conflict_answer = CONFLICT_RESPONSE_RENAME;
        conflict_name = names[i / 2];
        (i % 2 == 0 ? nemo_file_operations_copy : nemo_file_operations_move) (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        /* Asked again, and skipped */
        g_assert_cmpint (n_conflicts, ==, 2);
        g_assert_cmpint (n_errors, ==, 0);
        assert_tree ("dst", "f sub");
        assert_tree ("src", "f");
    }
}

static void
test_move_over_itself (void)
{
    int i;

    /* The same folder in two places, as with a bind mount */
    for (i = 0; i < 2; i++) {
        start ("rmdir dst; ln -s src dst; mkdir src/D; echo x > src/D/x; echo precious > src/f");
        (i == 0 ? nemo_file_operations_copy : nemo_file_operations_move) (files ("src/f", "src/D", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        g_assert_cmpint (n_conflicts, ==, 0);
        g_assert_cmpint (n_errors, ==, 2);
        assert_tree ("src", "D D/x f");
        assert_contents ("src/f", "precious\n");
    }

    /* Another name of the same file can be replaced */
    start ("echo 1 > src/f; ln src/f dst/f; ln src/f src/g; echo 2 > dst/other");
    nemo_file_operations_copy (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_conflicts, ==, 1);
    g_assert_cmpint (n_errors, ==, 0);
    assert_contents ("dst/f", "1\n");
    assert_contents ("src/f", "1\n");
}

/* Only run by hand, in a mount namespace: unshare -rm test-nemo-file-operations */
static void
test_move_over_itself_mounted (void)
{
    g_autofree char *mounted = NULL;

    start ("echo precious > src/f; mount --bind src dst");
    mounted = sh ("ls dst");
    if (g_strcmp0 (mounted, "f") != 0) {
        g_test_skip ("Can't mount");
        return;
    }
    nemo_file_operations_move (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    g_free (sh ("umount dst"));
    assert_contents ("src/f", "precious\n");
    g_assert_cmpint (n_errors, ==, 1);
}

static void
test_replace_parent_of_source (void)
{
    start ("mkdir -p dst/A; echo f > dst/A/f; echo old > dst/f");
    conflict_answer = CONFLICT_RESPONSE_RENAME;
    conflict_name = "A";
    replace_after_rename = TRUE;
    nemo_file_operations_copy (files ("dst/A/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_contents ("dst/A/f", "f\n");
}

static void
test_trash_keeps_similar_favorites (void)
{
    XAppFavorites *favorites = xapp_favorites_get_default ();
    g_autoptr (GFile) sibling = file ("src/report-2025");
    g_autoptr (GFile) child = file ("src/report/child");
    g_autofree char *sibling_uri = g_file_get_uri (sibling);
    g_autofree char *child_uri = g_file_get_uri (child);

    start ("echo a > src/report-2025; mkdir src/report; echo b > src/report/child");
    xapp_favorites_add (favorites, sibling_uri);
    xapp_favorites_add (favorites, child_uri);
    while (xapp_favorites_get_n_favorites (favorites) < 2) {
        g_main_context_iteration (NULL, TRUE);
    }
    nemo_file_operations_trash_or_delete (files ("src/report", NULL), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (xapp_favorites_get_n_favorites (favorites), ==, 1);
    xapp_favorites_remove (favorites, sibling_uri);
}

/* Another filesystem for moves that need to copy, or NULL */
static char *
other_filesystem (void)
{
    const char *candidates[] = { "/var/tmp", "/dev/shm", NULL };
    GStatBuf here, there;
    int i;

    g_assert_cmpint (g_stat (scratch, &here), ==, 0);
    for (i = 0; candidates[i] != NULL; i++) {
        g_autofree char *dir = g_build_filename (candidates[i], "nemo-test-XXXXXX", NULL);

        if (g_stat (candidates[i], &there) == 0 && there.st_dev != here.st_dev && g_mkdtemp (dir) != NULL) {
            return g_steal_pointer (&dir);
        }
    }
    return NULL;
}

/* Stands in for a full disk */
static void
limit_file_size (rlim_t size)
{
    struct rlimit limit;

    getrlimit (RLIMIT_FSIZE, &limit);
    limit.rlim_cur = size;
    setrlimit (RLIMIT_FSIZE, &limit);
}

static void
test_failed_copy (void)
{
    /* Small file, and one large enough for a temporary name */
    const char *sizes[] = { "3M", "20M" };
    int i;

    for (i = 0; i < 2; i++) {
        g_autofree char *setup = g_strdup_printf ("head -c %s /dev/zero > src/new; cp src/new src/old; echo original > dst/old", sizes[i]);

        start (setup);
        limit_file_size (2 * 1024 * 1024);
        nemo_file_operations_copy (files ("src/new", "src/old", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        limit_file_size (RLIM_INFINITY);
        g_assert_cmpint (n_errors, ==, 2);
        assert_tree ("dst", "old");
        assert_contents ("dst/old", "original\n");
    }
}

static void
test_replace_file (void)
{
    g_autofree char *state = NULL;

    start ("echo new > src/a; chmod 640 src/a; touch -d 2001-02-03 src/a; echo old > dst/a; chmod 600 dst/a; "
           "echo new > src/b; echo target > real; ln -s ../real dst/b; "
           "echo new > src/c; mkdir ro; echo old > ro/c; chmod 555 ro");
    nemo_file_operations_copy (files ("src/a", "src/b", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 0);
    nemo_file_operations_copy (files ("src/c", NULL), NULL, folder ("ro"), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 1);
    assert_tree ("dst", "a b");
    assert_contents ("dst/a", "new\n");
    assert_contents ("dst/b", "new\n");
    assert_contents ("real", "target\n");
    assert_tree ("ro", "c");
    assert_contents ("ro/c", "old\n");
    state = sh ("stat -c %a-%y dst/a | cut -c1-14; chmod 755 ro");
    g_assert_cmpstr (state, ==, "640-2001-02-03");
}

static void
test_replace_with_failing_fsync (void)
{
    start ("echo new > src/f; echo precious > dst/f");
    fsync_errno = ENOSPC;
    nemo_file_operations_copy (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 1);
    assert_tree ("dst", "f");
    assert_contents ("dst/f", "precious\n");
}

static void
test_cancelled_copy (void)
{
    int i;

    for (i = 0; i < 2; i++) {
        NemoProgressInfo *info;

        start ("head -c 300M /dev/zero > src/big; echo original > dst/big");
        if (i == 0) {
            g_free (sh ("rm dst/big"));
        }
        nemo_file_operations_copy (files ("src/big", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        info = g_object_ref (nemo_progress_info_manager_get_all_infos (NEMO_PROGRESS_INFO_MANAGER (progress_manager))->data);
        /* Wait for the temporary file */
        while (TRUE) {
            g_autofree char *partial = sh ("ls dst | grep part");

            if (*partial != '\0' || nemo_progress_info_get_is_finished (info)) {
                break;
            }
            g_main_context_iteration (NULL, FALSE);
        }
        nemo_progress_info_cancel (info);
        run_operations ();
        g_object_unref (info);
        assert_tree ("dst", i == 0 ? "" : "big");
        if (i == 1) {
            assert_contents ("dst/big", "original\n");
        }
    }
}

static void
test_merge_into_linked_folder (void)
{
    int i;

    for (i = 0; i < 2; i++) {
        start ("mkdir -p src/foo real; echo new > src/foo/new; echo old > real/old; ln -s ../real dst/foo");
        (i == 0 ? nemo_file_operations_copy : nemo_file_operations_move) (files ("src/foo", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        g_assert_cmpint (n_conflicts, ==, 1);
        assert_tree ("dst", "foo@");
        assert_tree ("real", "new old");
        assert_tree ("src", i == 0 ? "foo foo/new" : "");

        /* A link back into the source */
        start ("mkdir -p src/foo/sub; echo new > src/foo/new; ln -s ../src/foo/sub dst/foo");
        (i == 0 ? nemo_file_operations_copy : nemo_file_operations_move) (files ("src/foo", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        run_operations ();
        g_assert_cmpint (n_errors, ==, 1);
        assert_tree ("dst", "foo@");
        assert_tree ("src", "foo foo/new foo/sub");
    }
}

static void
test_undo_redo_copy (void)
{
    g_autofree char *trashed = NULL;

    start ("mkdir -p src/foo/sub; echo a > src/foo/a; echo b > src/foo/sub/b; echo c > src/c");
    nemo_file_operations_copy (files ("src/foo", "src/c", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("dst", "c foo foo/a foo/sub foo/sub/b");
    g_free (sh ("echo edited > dst/c"));
    undo ();
    assert_tree ("dst", "");
    trashed = sh ("cat ../home/Trash/files/c");
    g_assert_cmpstr (trashed, ==, "edited");
    redo ();
    assert_tree ("dst", "c foo foo/a foo/sub foo/sub/b");
    undo ();
    assert_tree ("dst", "");
    assert_tree ("src", "c foo foo/a foo/sub foo/sub/b");

    /* Only what was added to an existing folder is taken out again */
    start ("mkdir -p src/foo/sub dst/foo; echo a > src/foo/a; echo b > src/foo/sub/b; echo x > dst/foo/x");
    nemo_file_operations_copy (files ("src/foo", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("dst", "foo foo/a foo/sub foo/sub/b foo/x");
    undo ();
    assert_tree ("dst", "foo foo/x");
    redo ();
    assert_tree ("dst", "foo foo/a foo/sub foo/sub/b foo/x");
}

static void
test_undo_redo_duplicate (void)
{
    start ("mkdir -p src/foo/sub; echo a > src/foo/a; echo b > src/foo/sub/b");
    nemo_file_operations_duplicate (files ("src/foo", NULL), NULL, NULL, NULL, NULL);
    run_operations ();
    undo ();
    assert_tree ("src", "foo foo/a foo/sub foo/sub/b");
    redo ();
    assert_tree ("src", "foo foo (copy) foo (copy)/a foo (copy)/sub foo (copy)/sub/b foo/a foo/sub foo/sub/b");
}

static void
test_undo_redo_link (void)
{
    start ("echo a > src/a; mkdir src/b");
    nemo_file_operations_link (files ("src/a", "src/b", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("dst", "a@ b@");
    undo ();
    assert_tree ("dst", "");
    redo ();
    assert_tree ("dst", "a@ b@");
    assert_tree ("src", "a b");
}

static void
test_undo_redo_move (void)
{
    g_autofree char *mode = NULL;

    /* Merged into an existing folder, from which it is taken apart again */
    start ("mkdir -p src/foo/sub/new dst/foo/sub; chmod 700 src/foo; chmod 750 src/foo/sub; echo a > src/foo/a; "
           "echo b > src/foo/sub/b; echo n > src/foo/sub/new/n; echo x > dst/foo/x");
    nemo_file_operations_move (files ("src/foo", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("src", "");
    assert_tree ("dst", "foo foo/a foo/sub foo/sub/b foo/sub/new foo/sub/new/n foo/x");
    undo ();
    assert_tree ("dst", "foo foo/sub foo/x");
    assert_tree ("src", "foo foo/a foo/sub foo/sub/b foo/sub/new foo/sub/new/n");
    mode = sh ("stat -c %a src/foo src/foo/sub | tr '\\n' ' '");
    g_assert_cmpstr (mode, ==, "700 750");
    redo ();
    assert_tree ("src", "");
    assert_tree ("dst", "foo foo/a foo/sub foo/sub/b foo/sub/new foo/sub/new/n foo/x");

    /* From different folders, one of them renamed on the way */
    start ("mkdir src/A src/B; echo 1 > src/A/one; echo 2 > src/B/two; echo 3 > src/B/three; echo old > dst/two");
    conflict_answer = CONFLICT_RESPONSE_AUTO_RENAME;
    nemo_file_operations_move (files ("src/A/one", "src/B/two", "src/B/three", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("dst", "one three two two (copy)");
    undo ();
    assert_tree ("dst", "two");
    assert_tree ("src", "A A/one B B/three B/two");
    assert_contents ("src/B/two", "2\n");
    redo ();
    assert_tree ("dst", "one three two two (copy)");
    g_assert_cmpint (n_errors, ==, 0);
}

static void
test_undo_move_across_filesystems (void)
{
    g_autofree char *other = other_filesystem ();
    g_autofree char *cleanup = NULL;

    if (other == NULL) {
        g_test_skip ("No second filesystem");
        return;
    }

    start ("mkdir -p src/foo/sub src/B; echo a > src/foo/a; echo b > src/foo/sub/b; ln -s a src/foo/link; echo c > src/B/c");
    nemo_file_operations_move (files ("src/foo", "src/B/c", NULL), NULL, folder (other), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("src", "B");
    assert_tree (other, "c foo foo/a foo/link@ foo/sub foo/sub/b");
    undo ();
    assert_tree ("src", "B B/c foo foo/a foo/link@ foo/sub foo/sub/b");
    assert_tree (other, "");
    redo ();
    assert_tree ("src", "B");
    assert_tree (other, "c foo foo/a foo/link@ foo/sub foo/sub/b");
    g_assert_cmpint (n_errors, ==, 0);

    cleanup = g_strdup_printf ("rm -rf '%s'", other);
    g_free (sh (cleanup));
}

static void
test_move_syncs_before_removing (void)
{
    g_autofree char *other = other_filesystem ();
    g_autofree char *cleanup = NULL;

    if (other == NULL) {
        g_test_skip ("No second filesystem");
        return;
    }

    start ("for i in 1 2 3 4 5; do echo $i > src/$i; done");
    nemo_file_operations_move (files ("src/1", "src/2", "src/3", "src/4", "src/5", NULL), NULL,
                               folder (other), NULL, NULL, NULL);
    run_operations ();
    /* All were still there for the only sync */
    g_assert_cmpint (n_syncs, ==, 1);
    g_assert_cmpint (n_unsynced, ==, 5);
    assert_tree ("src", "");
    assert_tree (other, "1 2 3 4 5");

    /* A copy that didn't make it to the disk isn't worth anything */
    start ("mkdir src/foo; echo 1 > src/foo/1; echo 6 > src/6");
    nemo_file_undo_manager_set_action (NULL);
    sync_errno = EIO;
    nemo_file_operations_move (files ("src/foo", "src/6", NULL), NULL, folder (other), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 1);
    assert_tree ("src", "6 foo foo/1");
    g_assert_cmpint (nemo_file_undo_manager_get_state (), ==, NEMO_FILE_UNDO_MANAGER_STATE_NONE);

    /* A folder that can't be opened to sync its filesystem */
    start ("echo 7 > src/7; ln -s nowhere src/8");
    cleanup = g_strdup_printf ("mkdir '%s/wo'; chmod 300 '%s/wo'", other, other);
    g_free (sh (cleanup));
    g_clear_pointer (&cleanup, g_free);
    cleanup = g_build_filename (other, "wo", NULL);
    fsync_errno = EIO;
    nemo_file_operations_move (files ("src/7", NULL), NULL, folder (cleanup), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 1);
    assert_tree ("src", "7 8@");
    fsync_errno = 0;
    nemo_file_operations_move (files ("src/7", "src/8", NULL), NULL, folder (cleanup), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("src", "");
    g_assert_cmpint (n_syncs, ==, 0);
    g_clear_pointer (&cleanup, g_free);

    /* Sources that can't be removed */
    start ("mkdir -p src/ro/sub; echo 1 > src/ro/sub/r; echo 2 > src/ro/s; chmod 555 src/ro/sub");
    nemo_file_operations_move (files ("src/ro", NULL), NULL, folder (other), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 1);
    assert_tree ("src", "ro ro/sub ro/sub/r");

    cleanup = g_strdup_printf ("chmod -R u+rwx '%s'; rm -rf '%s'", other, other);
    g_free (sh (cleanup));
}

static void
test_move_keeps_changed_sources (void)
{
    g_autofree char *other = other_filesystem ();
    g_autofree char *command = NULL;
    g_autofree char *kept = NULL;

    if (other == NULL) {
        g_test_skip ("No second filesystem");
        return;
    }

    /* Changed or replaced, also with the same size, before they are removed */
    start ("mkdir -p src/D/sub; for i in 1 2 3 4; do echo orig > src/D/sub/$i; done; echo x > src/D/x");
    during_sync = "echo more >> src/D/sub/1; echo ORIG > src/D/sub/2; cp -p src/D/sub/3 src/n; mv src/n src/D/sub/3";
    nemo_file_operations_move (files ("src/D", NULL), NULL, folder (other), NULL, NULL, NULL);
    run_operations ();
    assert_tree ("src", "D D/sub D/sub/1 D/sub/2 D/sub/3");
    assert_contents ("src/D/sub/1", "orig\nmore\n");
    assert_contents ("src/D/sub/2", "ORIG\n");
    /* One for each, none for the folders */
    g_assert_cmpint (n_errors, ==, 3);

    /* What was copied before a dialog doesn't wait for the answer */
    command = g_strdup_printf ("rm -rf '%s/D'; mkdir -p '%s/D' src/D; for i in 1 2 3 4 5 6; do echo $i > src/D/$i; "
                               "echo old > '%s/D/'$i; done; echo n > src/n; echo old > '%s/n'", other, other, other, other);
    start (command);
    during_dialog = "ls src/D | wc -l >> left";
    nemo_file_operations_move (files ("src/D", "src/n", NULL), NULL, folder (other), NULL, NULL, NULL);
    run_operations ();
    /* The merge, then each of the files with one less */
    kept = sh ("grep -v 6 left | tr '\\n' ' '");
    g_assert_cmpstr (kept, ==, "5 4 3 2 1");
    assert_tree ("src", "");
    g_assert_cmpint (n_errors, ==, 0);

    g_free (command);
    command = g_strdup_printf ("rm -rf '%s'", other);
    g_free (sh (command));
}

static void
test_undo_after_skip (void)
{
    g_autoptr (GFile) dir = file ("dst");
    g_autofree char *uri = g_file_get_uri (dir);

    /* Nothing done, so the previous action stays */
    start ("echo 1 > src/f; echo 2 > dst/f; echo 3 > src/g; mkdir ro; chmod 555 ro");
    nemo_file_operations_move (files ("src/g", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    conflict_answer = CONFLICT_RESPONSE_SKIP;
    nemo_file_operations_move (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    nemo_file_operations_copy (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    nemo_file_operations_link (files ("src/f", NULL), NULL, folder ("ro"), NULL, NULL, NULL);
    run_operations ();
    g_free (sh ("chmod 555 dst"));
    nemo_file_operations_new_folder (NULL, NULL, uri, NULL, NULL);
    run_operations ();
    g_free (sh ("chmod 755 dst"));
    g_assert_cmpint (n_conflicts, ==, 2);
    g_assert_cmpint (n_errors, ==, 2);
    undo ();
    assert_tree ("src", "f g");

    /* A redo that skips must not lead to undoing something else */
    start ("echo 1 > src/f");
    nemo_file_operations_copy (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    undo ();
    g_free (sh ("echo other > dst/f"));
    conflict_answer = CONFLICT_RESPONSE_SKIP;
    redo ();
    g_assert_cmpint (nemo_file_undo_manager_get_state (), ==, NEMO_FILE_UNDO_MANAGER_STATE_NONE);
    assert_contents ("dst/f", "other\n");

    /* An undo doesn't keep the next operation from being undoable */
    start ("echo 1 > src/f");
    nemo_file_operations_link (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    undo ();
    nemo_file_operations_move (files ("src/f", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
    run_operations ();
    undo ();
    assert_tree ("src", "f");
}

static void
test_undo_permissions (void)
{
    const char *modes = "find src/foo | LC_ALL=C sort | xargs stat -c %a | tr '\\n' ' '";
    g_autoptr (GFile) dir = file ("src/foo");
    g_autofree char *uri = g_file_get_uri (dir);
    g_autofree char *changed = NULL;
    g_autofree char *undone = NULL;

    start ("mkdir -p src/foo/sub; echo a > src/foo/a; echo b > src/foo/sub/b; "
           "chmod 640 src/foo/a; chmod 600 src/foo/sub/b; chmod 600 src/foo; chmod 700 src/foo; chmod 750 src/foo/sub");
    g_free (sh ("chmod 600 src/foo"));
    nemo_file_set_permissions_recursive (uri, 0444, 0777, 0755, 0777, NULL, NULL);
    run_operations ();
    changed = sh (modes);
    g_assert_cmpstr (changed, ==, "755 444 755 444");
    undo ();
    /* The folder was not accessible before */
    undone = sh ("stat -c %a src/foo; chmod 700 src/foo; stat -c %a src/foo/a src/foo/sub src/foo/sub/b");
    g_assert_cmpstr (undone, ==, "600\n640\n750\n600");
}

static void
test_undo_redo_create (void)
{
    g_autoptr (GFile) dir = file ("dst");
    g_autoptr (GFile) template = file ("src/template.txt");
    g_autofree char *uri = g_file_get_uri (dir);
    g_autofree char *template_uri = g_file_get_uri (template);
    /* Not terminated, as from a drop */
    g_autofree char *contents = g_memdup ("dropped", 7);

    start ("echo template > src/template.txt");
    nemo_file_operations_new_file (NULL, NULL, uri, NULL, NULL, 0, NULL, NULL);
    run_operations ();
    undo ();
    assert_tree ("dst", "");
    redo ();
    assert_tree ("dst", "Untitled Document");

    nemo_file_operations_new_file (NULL, NULL, uri, "text", contents, 7, NULL, NULL);
    run_operations ();
    undo ();
    redo ();
    assert_contents ("dst/text", "dropped");

    nemo_file_operations_new_file_from_template (NULL, NULL, uri, NULL, template_uri, NULL, NULL);
    run_operations ();
    undo ();
    redo ();
    assert_contents ("dst/template.txt", "template\n");

    /* A redo that ends up with another name is undone under that name */
    nemo_file_operations_new_folder (NULL, NULL, uri, NULL, NULL);
    run_operations ();
    undo ();
    g_free (sh ("mkdir 'dst/Untitled Folder'; echo x > 'dst/Untitled Folder/x'"));
    redo ();
    undo ();
    assert_contents ("dst/Untitled Folder/x", "x\n");
}

static void
test_fat_names (void)
{
    const char *names[][2] = {
        { "raport: \305\202\303\263d\305\272.txt", "raport_ \305\202\303\263d\305\272.txt" },
        { "\346\227\245\346\234\254", "\346\227\245\346\234\254" },
        { "a\tb?", "a_b_" },
    };
    const char *types[] = { "msdos", "exfat", "ntfs", "ntfs3", "fuse" };
    guint i, j;

    for (i = 0; i < G_N_ELEMENTS (names); i++) {
        for (j = 0; j < G_N_ELEMENTS (types); j++) {
            g_autofree char *name = g_strdup (names[i][0]);

            make_file_name_valid_for_dest_fs (name, types[j]);
            g_assert_cmpstr (name, ==, names[i][1]);
        }
    }
}

static void
test_copy_file_with_name (void)
{
    g_autoptr (GFile) source = file ("src/foo");
    g_autoptr (GFile) dest = file ("dst");

    start ("mkdir src/foo; echo a > src/foo/a; echo b > src/foo/b");
    nemo_file_operations_copy_file (source, dest, NULL, "renamed", NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_conflicts, ==, 0);
    assert_tree ("dst", "renamed renamed/a renamed/b");
}

static void
test_progress_is_complete (void)
{
    const char *setups[] = { "echo a > src/a", "echo a > src/a; chmod 0 src/a" };
    int i;

    for (i = 0; i < 2; i++) {
        NemoProgressInfo *info;

        start (setups[i]);
        nemo_file_operations_copy (files ("src/a", NULL), NULL, folder ("dst"), NULL, NULL, NULL);
        info = g_object_ref (nemo_progress_info_manager_get_all_infos (NEMO_PROGRESS_INFO_MANAGER (progress_manager))->data);
        run_operations ();
        g_assert_cmpint (n_errors, ==, i);
        g_assert_cmpint (nemo_progress_info_get_is_complete (info), ==, i == 0);
        g_object_unref (info);
    }
}

static void
test_delete (void)
{
    start ("mkdir -p src/foo/sub real; echo a > src/foo/a; echo b > src/foo/sub/b; echo x > real/x; ln -s ../../real src/foo/link");
    nemo_file_operations_delete (files ("src/foo", NULL), NULL, NULL, NULL);
    run_operations ();
    g_assert_cmpint (n_errors, ==, 0);
    assert_tree ("src", "");
    assert_tree ("real", "x");
}

int
main (int argc, char *argv[])
{
    g_autofree char *top = g_dir_make_tmp ("nemo-test-XXXXXX", NULL);
    g_autofree char *home = g_build_filename (top, "home", NULL);
    g_autofree char *schemas = g_build_filename (top, "schemas", NULL);
    g_autofree char *compile = g_strdup_printf ("glib-compile-schemas --targetdir='%s' '%s'", schemas, SCHEMA_DIR);
    g_autofree char *cleanup = g_strdup_printf ("chmod -R u+rwx '%s' && rm -rf '%s'", top, top);
    int result;

    /* Nothing here may reach the user's session, settings or trash */
    g_setenv ("HOME", home, TRUE);
    g_setenv ("XDG_DATA_HOME", home, TRUE);
    g_setenv ("XDG_CONFIG_HOME", home, TRUE);
    g_setenv ("XDG_CACHE_HOME", home, TRUE);
    g_setenv ("GIO_USE_VFS", "local", TRUE);
    g_setenv ("GSETTINGS_BACKEND", "memory", TRUE);
    g_setenv ("GSETTINGS_SCHEMA_DIR", schemas, TRUE);
    g_setenv ("DBUS_SESSION_BUS_ADDRESS", "disabled:", TRUE);
    g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", "disabled:", TRUE);

    scratch = g_build_filename (top, "scratch", NULL);
    g_mkdir (home, 0700);
    g_mkdir (schemas, 0700);
    g_mkdir (scratch, 0700);
    g_assert_true (g_spawn_command_line_sync (compile, NULL, NULL, NULL, NULL));

    g_test_init (&argc, &argv, NULL);
    /* No session bus to inhibit suspend on, no trash:/// to monitor */
    g_log_set_always_fatal (G_LOG_FATAL_MASK | G_LOG_LEVEL_ERROR);

    signal (SIGXFSZ, SIG_IGN);

    nemo_global_preferences_init ();
    g_settings_set_boolean (nemo_preferences, NEMO_PREFERENCES_CONFIRM_TRASH, FALSE);
    /* The application's progress window keeps this alive */
    progress_manager = G_OBJECT (nemo_progress_info_manager_new ());

    g_test_add_func ("/file-operations/replace-folder-keeps-link-target", test_replace_folder_keeps_link_target);
    g_test_add_func ("/file-operations/rename-to-path", test_rename_to_path);
    g_test_add_func ("/file-operations/move-over-itself", test_move_over_itself);
    if (geteuid () == 0) {
        g_test_add_func ("/file-operations/move-over-itself-mounted", test_move_over_itself_mounted);
    }
    g_test_add_func ("/file-operations/replace-parent-of-source", test_replace_parent_of_source);
    g_test_add_func ("/file-operations/merge-into-linked-folder", test_merge_into_linked_folder);
    g_test_add_func ("/file-operations/failed-copy", test_failed_copy);
    g_test_add_func ("/file-operations/replace-file", test_replace_file);
    g_test_add_func ("/file-operations/replace-with-failing-fsync", test_replace_with_failing_fsync);
    g_test_add_func ("/file-operations/cancelled-copy", test_cancelled_copy);
    g_test_add_func ("/file-operations/undo-redo-copy", test_undo_redo_copy);
    g_test_add_func ("/file-operations/undo-redo-duplicate", test_undo_redo_duplicate);
    g_test_add_func ("/file-operations/undo-redo-link", test_undo_redo_link);
    g_test_add_func ("/file-operations/undo-redo-move", test_undo_redo_move);
    g_test_add_func ("/file-operations/undo-move-across-filesystems", test_undo_move_across_filesystems);
    g_test_add_func ("/file-operations/move-syncs-before-removing", test_move_syncs_before_removing);
    g_test_add_func ("/file-operations/undo-redo-create", test_undo_redo_create);
    g_test_add_func ("/file-operations/move-keeps-changed-sources", test_move_keeps_changed_sources);
    g_test_add_func ("/file-operations/undo-after-skip", test_undo_after_skip);
    g_test_add_func ("/file-operations/undo-permissions", test_undo_permissions);
    g_test_add_func ("/file-operations/copy-file-with-name", test_copy_file_with_name);
    g_test_add_func ("/file-operations/progress-is-complete", test_progress_is_complete);
    g_test_add_func ("/file-operations/delete", test_delete);
    g_test_add_func ("/file-operations/fat-names", test_fat_names);
    g_test_add_func ("/file-operations/trash-keeps-similar-favorites", test_trash_keeps_similar_favorites);

    result = g_test_run ();
    nemo_file_undo_manager_set_action (NULL);
    g_slist_free_full (arguments, free_file_list);
    if (system (cleanup) != 0) {
        g_printerr ("Could not remove %s\n", top);
    }
    return result;
}
