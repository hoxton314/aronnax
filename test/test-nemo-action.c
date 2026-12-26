#include <config.h>

#include <libnemo-private/nemo-action.h>
#include <libnemo-private/nemo-file.h>
#include <libnemo-private/nemo-global-preferences.h>

#include <glib/gstdio.h>
#include <gtk/gtk.h>

/* Writes its arguments, one per line, to the file "out" next to it. The rename makes
 * the file appear with its content. */
#define DUMP_SCRIPT \
    "#!/bin/sh\n" \
    "d=${0%/*}\n" \
    "for a; do printf '<%s>\\n' \"$a\"; done > \"$d/out.part\"\n" \
    "mv \"$d/out.part\" \"$d/out\"\n"

typedef struct {
    gchar *dir;
    gchar *out;
} Fixture;

static void
set_up (Fixture *f, gconstpointer data)
{
    g_autofree gchar *script = NULL;
    GError *error = NULL;

    f->dir = g_dir_make_tmp ("nemo-action-XXXXXX", &error);
    g_assert_no_error (error);
    f->out = g_build_filename (f->dir, "out", NULL);

    script = g_build_filename (f->dir, "dump", NULL);
    g_file_set_contents (script, DUMP_SCRIPT, -1, &error);
    g_assert_no_error (error);
    g_assert_cmpint (g_chmod (script, 0755), ==, 0);
}

static void
tear_down (Fixture *f, gconstpointer data)
{
    GDir *dir = g_dir_open (f->dir, 0, NULL);
    const gchar *name;

    while ((name = g_dir_read_name (dir)) != NULL) {
        g_autofree gchar *path = g_build_filename (f->dir, name, NULL);
        g_remove (path);
    }
    g_dir_close (dir);
    g_rmdir (f->dir);
    g_free (f->dir);
    g_free (f->out);
}

static NemoAction *
make_action (Fixture *f, const gchar *keys)
{
    static gint serial = 0;
    g_autofree gchar *name = g_strdup_printf ("test-%d.nemo_action", serial++);
    g_autofree gchar *path = g_build_filename (f->dir, name, NULL);
    g_autofree gchar *content = g_strdup_printf ("[Nemo Action]\nName=Test\nSelection=any\nExtensions=any;\n%s\n", keys);
    GError *error = NULL;

    g_file_set_contents (path, content, -1, &error);
    g_assert_no_error (error);

    return nemo_action_new (name, path);
}

static NemoFile *
get_file (Fixture *f, const gchar *name)
{
    g_autofree gchar *path = g_build_filename (f->dir, name, NULL);
    g_autoptr (GFile) location = g_file_new_for_path (path);

    g_file_set_contents (path, "", -1, NULL);

    return nemo_file_get (location);
}

/* Activates an action with the given Exec line, where DIR is the test's folder, on a
 * file and returns what the script it runs got. */
static gchar *
run (Fixture *f, const gchar *exec, const gchar *extra_keys, const gchar *name)
{
    g_autoptr (GString) keys = g_string_new (exec);
    g_autoptr (NemoAction) action = NULL;
    NemoFile *file = get_file (f, name);
    g_autoptr (GFile) dir = g_file_new_for_path (f->dir);
    NemoFile *parent = nemo_file_get (dir);
    GList selection = { file, NULL, NULL };
    gchar *out = NULL;
    gint i;

    g_string_replace (keys, "DIR", f->dir, 0);
    g_string_prepend (keys, "Exec=");
    g_string_append_printf (keys, "\n%s", extra_keys);

    action = make_action (f, keys->str);
    g_assert_nonnull (action);

    nemo_action_activate (action, &selection, parent, NULL);

    for (i = 0; i < 500 && out == NULL; i++) {
        g_usleep (10 * 1000);
        g_file_get_contents (f->out, &out, NULL, NULL);
    }
    g_assert_nonnull (out);
    g_remove (f->out);

    nemo_file_unref (file);
    nemo_file_unref (parent);

    return out;
}

#define assert_run(f, exec, keys, name, ...) \
G_STMT_START { \
    g_autofree gchar *_out = run (f, exec, keys, name); \
    g_autofree gchar *_expected = g_strconcat (__VA_ARGS__, NULL); \
    g_assert_cmpstr (_out, ==, _expected); \
} G_STMT_END

#define APOSTROPHE "it's a.zip"
#define NASTY "a \"b\" 'c' \\ $(d);&#`e`.zip"

static void
test_exec_unquoted (Fixture *f, gconstpointer data)
{
    assert_run (f, "DIR/dump %F", "", APOSTROPHE, "<", f->dir, "/" APOSTROPHE ">\n");
    assert_run (f, "DIR/dump %U", "", APOSTROPHE, "<file://", f->dir, "/it's%20a.zip>\n");
    assert_run (f, "DIR/dump %f x", "", APOSTROPHE, "<" APOSTROPHE ">\n<x>\n");
    assert_run (f, "DIR/dump --name=%N", "", "a --delete b", "<--name=a --delete b>\n");
    assert_run (f, "DIR/dump %P/%e.png", "", APOSTROPHE, "<", f->dir, "/it's a.png>\n");
    assert_run (f, "DIR/dump %F %f", "", NASTY, "<", f->dir, "/" NASTY ">\n<" NASTY ">\n");
}

static void
test_exec_quoted (Fixture *f, gconstpointer data)
{
    /* The quotes are in the Exec line... */
    assert_run (f, "DIR/dump \"about %f, really\"", "", APOSTROPHE, "<about " APOSTROPHE ", really>\n");
    assert_run (f, "DIR/dump 'about %f, really'", "", APOSTROPHE, "<about " APOSTROPHE ", really>\n");
    assert_run (f, "DIR/dump \"%f\" '%f'", "", NASTY, "<" NASTY ">\n<" NASTY ">\n");
    assert_run (f, "DIR/dump \"%U\" '%U'", "", "it's", "<file://", f->dir, "/it's>\n<file://", f->dir, "/it's>\n");

    /* ...or come from the Quote key... */
    assert_run (f, "DIR/dump %F %U", "Quote=double", "it's", "<", f->dir, "/it's>\n<file://", f->dir, "/it's>\n");
    assert_run (f, "DIR/dump %F %U", "Quote=single", "it's", "<", f->dir, "/it's>\n<file://", f->dir, "/it's>\n");
    assert_run (f, "DIR/dump %f", "Quote=single", APOSTROPHE, "<" APOSTROPHE ">\n");

    /* ...or both. */
    assert_run (f, "DIR/dump '%U'", "Quote=single", "it's", "<file://", f->dir, "/it's>\n");
    assert_run (f, "DIR/dump \"%U\"", "Quote=double", "it's", "<file://", f->dir, "/it's>\n");
}

/* Paths in a quoted script keep their backslashes for the nested shell. */
static void
test_exec_nested_shell (Fixture *f, gconstpointer data)
{
    assert_run (f, "sh -c \"DIR/dump %F\"", "", APOSTROPHE, "<", f->dir, "/" APOSTROPHE ">\n");
    assert_run (f, "sh -c 'DIR/dump %F'", "", APOSTROPHE, "<", f->dir, "/" APOSTROPHE ">\n");
    assert_run (f, "sh -c \"DIR/dump '%f'\"", "", "a b", "<a b>\n");
    assert_run (f, "sh -c 'DIR/dump \"%f\"'", "", APOSTROPHE, "<" APOSTROPHE ">\n");

    /* The form the documentation recommends. */
    assert_run (f, "sh -c 'DIR/dump \"$@\"' sh %F %f", "", NASTY, "<", f->dir, "/" NASTY ">\n<" NASTY ">\n");
}


static gboolean
is_visible (Fixture *f, const gchar *keys, const gchar *name)
{
    g_autofree gchar *expanded = NULL;
    g_autoptr (NemoAction) action = NULL;
    g_autoptr (GString) str = g_string_new (keys);
    g_autoptr (GFile) dir = g_file_new_for_path (f->dir);
    NemoFile *file = get_file (f, name);
    NemoFile *parent = nemo_file_get (dir);
    GList selection = { file, NULL, NULL };

    g_string_replace (str, "DIR", f->dir, 0);
    expanded = g_strdup_printf ("Exec=true\n%s", str->str);
    action = make_action (f, expanded);
    g_assert_nonnull (action);

    while (g_main_context_iteration (NULL, FALSE));

    nemo_action_update_display_state (action, &selection, parent, FALSE, NULL);

    nemo_file_unref (file);
    nemo_file_unref (parent);

    return gtk_action_get_visible (GTK_ACTION (action));
}

static void
test_gsettings_condition (Fixture *f, gconstpointer data)
{
    g_assert_true (is_visible (f, "Conditions=gsettings org.aronnax.preferences enable-delete b eq true;", "a"));
    g_assert_false (is_visible (f, "Conditions=gsettings org.aronnax.preferences enable-delete b eq false;", "a"));

    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "*no setting*");
    g_assert_false (is_visible (f, "Conditions=gsettings org.example.missing some-key;", "a"));
    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "*no setting*");
    g_assert_false (is_visible (f, "Conditions=gsettings org.aronnax.preferences missing-key;", "a"));

    /* A schema that needs a path */
    g_test_expect_message ("Aronnax", G_LOG_LEVEL_WARNING, "*no setting*");
    g_assert_false (is_visible (f, "Conditions=gsettings org.cinnamon.desktop.keybindings.custom-keybinding name;", "a"));
    g_test_assert_expected_messages ();
}

static void
test_exec_condition (Fixture *f, gconstpointer data)
{
    g_assert_true (is_visible (f, "Conditions=exec true;", "a"));
    g_assert_false (is_visible (f, "Conditions=exec false;", "a"));
    g_assert_false (is_visible (f, "Conditions=exec <missing-script %F>;", "a"));
}

static void
test_locations_and_files (Fixture *f, gconstpointer data)
{
    /* Absolute paths */
    g_assert_true (is_visible (f, "Files=DIR/a.txt;", "a.txt"));
    g_assert_false (is_visible (f, "Files=DIR/a.txt;", "b.txt"));
    g_assert_false (is_visible (f, "Files=!DIR/a.txt;", "a.txt"));
    g_assert_true (is_visible (f, "Files=!DIR/a.txt;", "b.txt"));
    g_assert_true (is_visible (f, "Locations=DIR;", "a.txt"));
    g_assert_true (is_visible (f, "Locations=DIR/;", "a.txt"));
    g_assert_false (is_visible (f, "Locations=!DIR;", "a.txt"));
    g_assert_false (is_visible (f, "Locations=/usr;", "a.txt"));

    /* The home directory, which is the test's folder's parent here */
    g_assert_true (is_visible (f, "Files=~/*/a.txt;", "a.txt"));
    g_assert_false (is_visible (f, "Files=!~/*/a.txt;", "a.txt"));

    /* Names */
    g_assert_true (is_visible (f, "Files=*~;", "a.txt~"));
    g_assert_true (is_visible (f, "Files=a.txt;", "a.txt"));
    g_assert_false (is_visible (f, "Files=.bash*;!.bashrc;", ".bashrc"));
    g_assert_true (is_visible (f, "Files=.bash*;!.bashrc;", ".bash_profile"));
}

#define add(path, func) g_test_add (path, Fixture, NULL, set_up, func, tear_down)

int
main (int argc, char *argv[])
{
    /* g_dir_make_tmp() makes the test folders right in here */
    g_setenv ("HOME", g_get_tmp_dir (), TRUE);

    if (!gtk_init_check (&argc, &argv)) {
        return 77; /* Skipped: there is no display */
    }

    g_test_init (&argc, &argv, NULL);
    nemo_global_preferences_init ();

    add ("/action/exec/unquoted", test_exec_unquoted);
    add ("/action/exec/quoted", test_exec_quoted);
    add ("/action/exec/nested-shell", test_exec_nested_shell);

    add ("/action/condition/gsettings", test_gsettings_condition);
    add ("/action/condition/exec", test_exec_condition);
    add ("/action/locations-and-files", test_locations_and_files);

    return g_test_run ();
}
