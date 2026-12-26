/* aronnax-picker.c - file picker mode for Aronnax windows
 *
 * Copyright (C) 2026 Aronnax contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * A picker is an ordinary NemoWindow with a bar at the bottom (filter, file
 * name, Cancel, accept). Everything else - sidebar, bookmarks, network places,
 * location bar, views, search - is the file manager itself. The views call the
 * hooks at the end of this file to filter files, to turn "open file" into
 * "choose file" and to report selection changes.
 */

#include <config.h>

#include "aronnax-picker.h"

#include "nemo-application.h"
#include "nemo-window.h"
#include "nemo-window-private.h"
#include "nemo-window-slot.h"
#include "nemo-view.h"

#include <libnemo-private/nemo-global-preferences.h>

#include <glib/gi18n.h>

#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/gdkwayland.h>
#endif
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif

#define PICKER_KEY "aronnax-picker"

typedef struct {
    gchar *name;
    GPtrArray *patterns;   /* GPatternSpec*, case-folded */
    GPtrArray *mime_types; /* gchar* */
    gboolean matches_all;  /* pattern "*", any-MIME wildcard, or no rules */
} PickerFilter;

struct _AronnaxPicker {
    GObject parent_instance;

    AronnaxPickerMode mode;
    gchar *title;
    gchar *accept_label;
    gboolean multiple;
    gboolean modal;
    gchar *current_name;
    gchar **save_names;    /* SAVE_FILES: the names the app will create */
    GFile *start_location;
    gchar *parent_handle;

    GPtrArray *filters; /* PickerFilter* */
    gint current_filter;

    NemoWindow *window;
    GtkWidget *filter_combo;
    GtkWidget *name_entry;
    GtkWidget *accept_button;
    gulong title_handler;

    gboolean finished;
    GList *files; /* GFile* */
};

enum {
    RESPONSE,
    LAST_SIGNAL
};

static guint signals[LAST_SIGNAL];

G_DEFINE_TYPE (AronnaxPicker, aronnax_picker, G_TYPE_OBJECT)

static void
picker_filter_free (PickerFilter *filter)
{
    g_free (filter->name);
    g_ptr_array_unref (filter->patterns);
    g_ptr_array_unref (filter->mime_types);
    g_free (filter);
}

static void
aronnax_picker_finalize (GObject *object)
{
    AronnaxPicker *picker = ARONNAX_PICKER (object);

    g_free (picker->title);
    g_free (picker->accept_label);
    g_free (picker->current_name);
    g_strfreev (picker->save_names);
    g_clear_object (&picker->start_location);
    g_free (picker->parent_handle);
    g_ptr_array_unref (picker->filters);
    g_list_free_full (picker->files, g_object_unref);

    G_OBJECT_CLASS (aronnax_picker_parent_class)->finalize (object);
}

static void
aronnax_picker_class_init (AronnaxPickerClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);

    object_class->finalize = aronnax_picker_finalize;

    signals[RESPONSE] = g_signal_new ("response",
                                      G_TYPE_FROM_CLASS (klass),
                                      G_SIGNAL_RUN_LAST,
                                      0, NULL, NULL, NULL,
                                      G_TYPE_NONE, 1, G_TYPE_INT);
}

static void
aronnax_picker_init (AronnaxPicker *picker)
{
    picker->filters = g_ptr_array_new_with_free_func ((GDestroyNotify) picker_filter_free);
    picker->current_filter = -1;
}

AronnaxPicker *
aronnax_picker_new (AronnaxPickerMode mode)
{
    AronnaxPicker *picker = g_object_new (ARONNAX_TYPE_PICKER, NULL);

    picker->mode = mode;
    return picker;
}

void
aronnax_picker_set_title (AronnaxPicker *picker, const gchar *title)
{
    g_free (picker->title);
    picker->title = g_strdup (title);
}

void
aronnax_picker_set_accept_label (AronnaxPicker *picker, const gchar *label)
{
    g_free (picker->accept_label);
    picker->accept_label = g_strdup (label);
}

void
aronnax_picker_set_multiple (AronnaxPicker *picker, gboolean multiple)
{
    picker->multiple = multiple;
}

void
aronnax_picker_set_modal (AronnaxPicker *picker, gboolean modal)
{
    picker->modal = modal;
}

void
aronnax_picker_set_current_name (AronnaxPicker *picker, const gchar *name)
{
    g_free (picker->current_name);
    picker->current_name = g_strdup (name);
}

void
aronnax_picker_set_save_names (AronnaxPicker *picker, const gchar *const *names)
{
    g_strfreev (picker->save_names);
    picker->save_names = g_strdupv ((gchar **) names);
}

void
aronnax_picker_set_start_location (AronnaxPicker *picker, GFile *location)
{
    g_set_object (&picker->start_location, location);
}

void
aronnax_picker_set_parent_handle (AronnaxPicker *picker, const gchar *handle)
{
    g_free (picker->parent_handle);
    picker->parent_handle = g_strdup (handle);
}

gint
aronnax_picker_add_filter (AronnaxPicker      *picker,
                           const gchar        *name,
                           const gchar *const *patterns,
                           const gchar *const *mime_types)
{
    PickerFilter *filter = g_new0 (PickerFilter, 1);

    filter->name = g_strdup (name);
    filter->patterns = g_ptr_array_new_with_free_func ((GDestroyNotify) g_pattern_spec_free);
    filter->mime_types = g_ptr_array_new_with_free_func (g_free);

    for (gint i = 0; patterns != NULL && patterns[i] != NULL; i++) {
        g_autofree gchar *folded = g_utf8_casefold (patterns[i], -1);
        if (g_strcmp0 (patterns[i], "*") == 0) {
            filter->matches_all = TRUE;
        }
        g_ptr_array_add (filter->patterns, g_pattern_spec_new (folded));
    }

    for (gint i = 0; mime_types != NULL && mime_types[i] != NULL; i++) {
        if (g_strcmp0 (mime_types[i], "*") == 0 || g_strcmp0 (mime_types[i], "*/*") == 0) {
            filter->matches_all = TRUE;
        }
        g_ptr_array_add (filter->mime_types, g_strdup (mime_types[i]));
    }

    if (filter->patterns->len == 0 && filter->mime_types->len == 0) {
        filter->matches_all = TRUE;
    }

    g_ptr_array_add (picker->filters, filter);

    if (picker->current_filter < 0) {
        picker->current_filter = 0;
    }

    return picker->filters->len - 1;
}

void
aronnax_picker_set_current_filter (AronnaxPicker *picker, gint index)
{
    if (index >= 0 && index < (gint) picker->filters->len) {
        picker->current_filter = index;
    }
}

gint
aronnax_picker_get_current_filter (AronnaxPicker *picker)
{
    return picker->current_filter;
}

GList *
aronnax_picker_get_files (AronnaxPicker *picker)
{
    return picker->files;
}

/* ------------------------------------------------------------------------ */

static NemoView *
picker_get_view (AronnaxPicker *picker)
{
    NemoWindowSlot *slot;

    if (picker->window == NULL) {
        return NULL;
    }

    slot = nemo_window_get_active_slot (picker->window);
    return slot != NULL ? nemo_window_slot_get_current_view (slot) : NULL;
}

static GFile *
picker_get_current_folder (AronnaxPicker *picker)
{
    NemoWindowSlot *slot;

    if (picker->window == NULL) {
        return NULL;
    }

    slot = nemo_window_get_active_slot (picker->window);
    return slot != NULL ? nemo_window_slot_get_location (slot) : NULL;
}

static GList *
picker_get_selection (AronnaxPicker *picker)
{
    NemoView *view = picker_get_view (picker);

    return view != NULL ? nemo_view_get_selection (view) : NULL;
}

/* Folders, symlinks to folders and things like network shares are navigated
 * into rather than picked. */
static gboolean
file_is_container (NemoFile *file)
{
    GFileType type = nemo_file_get_file_type (file);

    return type == G_FILE_TYPE_DIRECTORY ||
           type == G_FILE_TYPE_MOUNTABLE ||
           type == G_FILE_TYPE_SHORTCUT ||
           nemo_file_is_directory (file) ||
           nemo_file_is_mime_type (file, "inode/directory");
}

/* The name on disk. Launchers show their application's name instead, and remote
 * files (MTP, cloud drives) can have an opaque id as their real one. */
static gchar *
get_file_name (NemoFile *file)
{
    if (nemo_file_is_local (file)) {
        return g_filename_display_name (nemo_file_peek_name (file));
    }

    return nemo_file_get_display_name (file);
}

static gboolean
filter_matches (PickerFilter *filter, NemoFile *file)
{
    if (filter->patterns->len > 0) {
        g_autofree gchar *name = get_file_name (file);
        g_autofree gchar *folded = name != NULL ? g_utf8_casefold (name, -1) : NULL;

        for (guint i = 0; folded != NULL && i < filter->patterns->len; i++) {
            if (g_pattern_spec_match_string (g_ptr_array_index (filter->patterns, i), folded)) {
                return TRUE;
            }
        }
    }

    if (filter->mime_types->len > 0) {
        g_autofree gchar *mime = nemo_file_get_mime_type (file);

        for (guint i = 0; mime != NULL && i < filter->mime_types->len; i++) {
            const gchar *wanted = g_ptr_array_index (filter->mime_types, i);

            if (g_strcmp0 (wanted, "*") == 0 || g_strcmp0 (wanted, "*/*") == 0 ||
                g_content_type_is_a (mime, wanted) || g_content_type_equals (mime, wanted)) {
                return TRUE;
            }

            /* "image/any" style wildcards */
            if (g_str_has_suffix (wanted, "/*") &&
                strncmp (mime, wanted, strlen (wanted) - 1) == 0) {
                return TRUE;
            }
        }
    }

    return filter->patterns->len == 0 && filter->mime_types->len == 0;
}

/* Apps can only open local paths; the portal drops everything else. gvfs
 * locations (smb://, sftp://, ...) have a FUSE path while they are mounted.
 * Returns NULL for places without one, like network:/// or recent:///. */
static GFile *
location_to_local (GFile *location)
{
    g_autofree gchar *path = g_file_get_path (location);

    return path != NULL ? g_file_new_for_path (path) : NULL;
}

/* Same for a file in a view, where recent:/// and trash:/// items know the file
 * they stand for. */
static GFile *
file_to_local (NemoFile *file)
{
    g_autoptr(GFile) location = nemo_file_get_location (file);
    g_autoptr(GFile) target = NULL;
    GFile *local = location_to_local (location);

    if (local != NULL) {
        return local;
    }

    target = nemo_file_get_activation_location (file);
    return location_to_local (target);
}

#define PICKER_WINDOW_KEY "aronnax-picker-window"
#define PICKER_MAX_SCREEN_FRACTION 0.8
#define MAX_LISTED_NAMES 10
#define START_CHECK_TIMEOUT_MS 1500

static void
save_picker_size (NemoWindow *window)
{
    GdkWindow *gdk_window = gtk_widget_get_window (GTK_WIDGET (window));
    gint width, height;

    if (gdk_window == NULL ||
        (gdk_window_get_state (gdk_window) & (GDK_WINDOW_STATE_MAXIMIZED |
                                              GDK_WINDOW_STATE_FULLSCREEN |
                                              GDK_WINDOW_STATE_TILED))) {
        return;
    }

    gtk_window_get_size (GTK_WINDOW (window), &width, &height);
    g_settings_set (nemo_window_state, "picker-size", "(ii)", width, height);
}

/* Pickers get their own size instead of the navigation window geometry, which
 * is often a maximized or very wide window. */
static void
apply_picker_size (NemoWindow *window)
{
    GdkDisplay *display = gtk_widget_get_display (GTK_WIDGET (window));
    GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
    gint width, height;

    g_settings_get (nemo_window_state, "picker-size", "(ii)", &width, &height);

    if (monitor == NULL && gdk_display_get_n_monitors (display) > 0) {
        monitor = gdk_display_get_monitor (display, 0);
    }

    if (monitor != NULL) {
        GdkRectangle area;

        gdk_monitor_get_workarea (monitor, &area);
        width = MIN (width, (gint) (area.width * PICKER_MAX_SCREEN_FRACTION));
        height = MIN (height, (gint) (area.height * PICKER_MAX_SCREEN_FRACTION));
    }

    width = MAX (width, NEMO_WINDOW_MIN_WIDTH);
    height = MAX (height, NEMO_WINDOW_MIN_HEIGHT);

    gtk_window_unmaximize (GTK_WINDOW (window));
    gtk_window_set_default_size (GTK_WINDOW (window), width, height);
    gtk_window_resize (GTK_WINDOW (window), width, height);
}

static gboolean
destroy_window_idle (gpointer window)
{
    gtk_widget_destroy (GTK_WIDGET (window));
    return G_SOURCE_REMOVE;
}

static void
picker_finish (AronnaxPicker *picker, AronnaxPickerResponse response, GList *files)
{
    NemoWindow *window;

    if (picker->finished) {
        g_list_free_full (files, g_object_unref);
        return;
    }

    picker->finished = TRUE;
    picker->files = files;

    window = picker->window;
    picker->window = NULL;

    g_object_ref (picker);

    if (window != NULL) {
        save_picker_size (window);
        g_signal_handlers_disconnect_by_data (window, picker);
        g_object_set_data (G_OBJECT (window), PICKER_KEY, NULL);

        /* This can run inside an event handler of the view that the window
         * would take down with it. */
        gtk_widget_hide (GTK_WIDGET (window));
        g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, destroy_window_idle,
                         g_object_ref (window), g_object_unref);
    }

    g_signal_emit (picker, signals[RESPONSE], 0, response);
    g_object_unref (picker);
}

void
aronnax_picker_cancel (AronnaxPicker *picker)
{
    picker_finish (picker, ARONNAX_PICKER_RESPONSE_CANCEL, NULL);
}

/* Runs a modal dialog and destroys it. The request can be closed by the app in
 * the meantime, which takes the dialog and the picker's window with it: callers
 * must not go on unless they get the response they need. */
static gint
run_dialog (AronnaxPicker *picker, GtkWidget *dialog)
{
    gint response;

    g_object_ref (picker);
    g_object_ref (dialog);

    response = gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);

    if (picker->finished) {
        response = GTK_RESPONSE_NONE;
    }

    g_object_unref (dialog);
    g_object_unref (picker);

    return response;
}

static void
show_error (AronnaxPicker *picker, const gchar *primary, const gchar *secondary)
{
    GtkWidget *dialog;

    dialog = gtk_message_dialog_new (GTK_WINDOW (picker->window),
                                     GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                     GTK_MESSAGE_ERROR,
                                     GTK_BUTTONS_OK,
                                     "%s", primary);

    if (secondary != NULL) {
        gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (dialog), "%s", secondary);
    }

    run_dialog (picker, dialog);
}

static void
show_not_local_error (AronnaxPicker *picker, const gchar *name)
{
    g_autofree gchar *primary = g_strdup_printf (_("“%s” can't be used by other applications."), name);

    show_error (picker, primary, _("It has no path on this computer. Choose a location in a local or mounted folder."));
}

static gboolean
confirm_overwrite (AronnaxPicker *picker, const gchar *primary, const gchar *secondary)
{
    GtkWidget *dialog;

    dialog = gtk_message_dialog_new (GTK_WINDOW (picker->window),
                                     GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                     GTK_MESSAGE_QUESTION,
                                     GTK_BUTTONS_NONE,
                                     "%s", primary);
    gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (dialog), "%s", secondary);
    gtk_dialog_add_buttons (GTK_DIALOG (dialog),
                            _("_Cancel"), GTK_RESPONSE_CANCEL,
                            _("_Replace"), GTK_RESPONSE_ACCEPT,
                            NULL);
    gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_CANCEL);

    return run_dialog (picker, dialog) == GTK_RESPONSE_ACCEPT;
}

/* Whether new files can be created in @folder; tells the user why not. */
static gboolean
check_target_folder (AronnaxPicker *picker, GFile *folder)
{
    g_autoptr(GFileInfo) info = NULL;
    g_autofree gchar *name = g_file_get_parse_name (folder);
    g_autofree gchar *primary = NULL;

    info = g_file_query_info (folder,
                              G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE,
                              G_FILE_QUERY_INFO_NONE, NULL, NULL);

    if (info == NULL || g_file_info_get_file_type (info) != G_FILE_TYPE_DIRECTORY) {
        primary = g_strdup_printf (_("The location \"%s\" does not exist."), name);
        show_error (picker, primary, NULL);
        return FALSE;
    }

    if (g_file_info_has_attribute (info, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE) &&
        !g_file_info_get_attribute_boolean (info, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE)) {
        show_error (picker, _("You do not have permissions to access the destination folder."), name);
        return FALSE;
    }

    return TRUE;
}

static void
navigate_to (AronnaxPicker *picker, GFile *location)
{
    nemo_window_go_to (picker->window, location);
}

static void
accept_save (AronnaxPicker *picker)
{
    g_autoptr(GFile) folder = picker_get_current_folder (picker);
    g_autoptr(GFile) target = NULL;
    g_autoptr(GFile) local = NULL;
    g_autoptr(GError) error = NULL;
    const gchar *name;
    GFileType type;

    name = gtk_entry_get_text (GTK_ENTRY (picker->name_entry));

    if (folder == NULL || name == NULL || name[0] == '\0') {
        return;
    }

    if (g_path_is_absolute (name)) {
        target = g_file_new_for_path (name);
    } else if (name[0] == '~' && name[1] == '/') {
        g_autofree gchar *path = g_build_filename (g_get_home_dir (), name + 2, NULL);
        target = g_file_new_for_path (path);
    } else {
        target = g_file_get_child_for_display_name (folder, name, &error);
    }

    if (target == NULL) {
        gtk_widget_error_bell (picker->name_entry);
        return;
    }

    type = g_file_query_file_type (target, G_FILE_QUERY_INFO_NONE, NULL);

    if (type == G_FILE_TYPE_DIRECTORY) {
        gtk_entry_set_text (GTK_ENTRY (picker->name_entry), "");
        navigate_to (picker, target);
        return;
    }

    local = location_to_local (target);
    if (local == NULL) {
        show_not_local_error (picker, name);
        return;
    }

    if (type == G_FILE_TYPE_UNKNOWN) {
        g_autoptr(GFile) parent = g_file_get_parent (target);

        if (parent == NULL || !check_target_folder (picker, parent)) {
            return;
        }
    } else {
        g_autofree gchar *basename = g_file_get_basename (target);
        g_autofree gchar *display = g_filename_display_name (basename);
        g_autofree gchar *primary =
            g_strdup_printf (_("A file named “%s” already exists.  Do you want to replace it?"), display);

        if (!confirm_overwrite (picker, primary, _("Replacing it will overwrite its content."))) {
            return;
        }
    }

    picker_finish (picker, ARONNAX_PICKER_RESPONSE_OK,
                   g_list_prepend (NULL, g_steal_pointer (&local)));
}

/* SAVE_FILES: the app writes all its files into @folder without asking, so
 * whatever they would replace has to be confirmed here. */
static void
accept_save_files (AronnaxPicker *picker, GFile *folder)
{
    g_autoptr(GFile) local = location_to_local (folder);
    g_autoptr(GString) existing = g_string_new (NULL);
    guint n_existing = 0;

    if (local == NULL) {
        g_autofree gchar *name = g_file_get_parse_name (folder);

        show_not_local_error (picker, name);
        return;
    }

    if (!check_target_folder (picker, folder)) {
        return;
    }

    for (gint i = 0; picker->save_names != NULL && picker->save_names[i] != NULL; i++) {
        g_autoptr(GFile) child = g_file_get_child (folder, picker->save_names[i]);
        g_autofree gchar *display = g_filename_display_name (picker->save_names[i]);
        GFileType type = g_file_query_file_type (child, G_FILE_QUERY_INFO_NONE, NULL);

        if (type == G_FILE_TYPE_DIRECTORY) {
            g_autofree gchar *primary =
                g_strdup_printf (_("A folder named “%s” already exists here."), display);

            show_error (picker, primary, _("Choose another folder."));
            return;
        }

        if (type != G_FILE_TYPE_UNKNOWN) {
            if (n_existing < MAX_LISTED_NAMES) {
                g_string_append_printf (existing, "%s%s", n_existing > 0 ? "\n" : "", display);
            } else if (n_existing == MAX_LISTED_NAMES) {
                g_string_append (existing, "\n…");
            }

            n_existing++;
        }
    }

    if (n_existing > 0) {
        g_autofree gchar *primary =
            g_strdup_printf (ngettext ("%'d file already exists in this folder.  Do you want to replace it?",
                                       "%'d files already exist in this folder.  Do you want to replace them?",
                                       n_existing),
                             n_existing);

        if (!confirm_overwrite (picker, primary, existing->str)) {
            return;
        }
    }

    picker_finish (picker, ARONNAX_PICKER_RESPONSE_OK,
                   g_list_prepend (NULL, g_steal_pointer (&local)));
}

/* Finishes with the files (or, when picking folders, the folders) in
 * @nemo_files; the other kind is left out. */
static void
accept_files (AronnaxPicker *picker, GList *nemo_files, gboolean folders)
{
    GList *files = NULL;

    for (GList *l = nemo_files; l != NULL; l = l->next) {
        GFile *local;

        if (file_is_container (l->data) != folders) {
            continue;
        }

        local = file_to_local (l->data);

        if (local == NULL) {
            g_autofree gchar *name = nemo_file_get_display_name (l->data);

            g_list_free_full (files, g_object_unref);
            show_not_local_error (picker, name);
            return;
        }

        files = g_list_prepend (files, local);
    }

    if (files == NULL) {
        return;
    }

    /* Which one of them is not for us to decide. */
    if (files->next != NULL && !picker->multiple) {
        gtk_widget_error_bell (GTK_WIDGET (picker->window));
        g_list_free_full (files, g_object_unref);
        return;
    }

    picker_finish (picker, ARONNAX_PICKER_RESPONSE_OK, g_list_reverse (files));
}

static void
count_selection (GList *selection, guint *n_files, guint *n_containers)
{
    *n_files = 0;
    *n_containers = 0;

    for (GList *l = selection; l != NULL; l = l->next) {
        if (file_is_container (l->data)) {
            (*n_containers)++;
        } else {
            (*n_files)++;
        }
    }
}

static void
accept (AronnaxPicker *picker)
{
    GList *selection = picker_get_selection (picker);
    guint n_files, n_containers;

    count_selection (selection, &n_files, &n_containers);

    switch (picker->mode) {
    case ARONNAX_PICKER_OPEN:
        /* A single selected folder is opened, like in every file dialog. */
        if (n_files == 0 && n_containers == 1) {
            g_autoptr(GFile) location = nemo_file_get_location (selection->data);
            navigate_to (picker, location);
        } else {
            accept_files (picker, selection, FALSE);
        }
        break;

    case ARONNAX_PICKER_OPEN_FOLDER:
        if (n_containers > 0) {
            accept_files (picker, selection, TRUE);
        } else {
            g_autoptr(GFile) folder = picker_get_current_folder (picker);
            GFile *local = folder != NULL ? location_to_local (folder) : NULL;

            if (local != NULL) {
                picker_finish (picker, ARONNAX_PICKER_RESPONSE_OK, g_list_prepend (NULL, local));
            } else if (folder != NULL) {
                g_autofree gchar *name = g_file_get_parse_name (folder);
                show_not_local_error (picker, name);
            }
        }
        break;

    case ARONNAX_PICKER_SAVE_FILES: {
        g_autoptr(GFile) folder = NULL;

        for (GList *l = selection; l != NULL && folder == NULL; l = l->next) {
            if (file_is_container (l->data)) {
                folder = nemo_file_get_location (l->data);
            }
        }

        if (folder == NULL) {
            folder = picker_get_current_folder (picker);
        }

        if (folder != NULL && n_containers <= 1) {
            accept_save_files (picker, folder);
        }
        break;
    }

    case ARONNAX_PICKER_SAVE:
        accept_save (picker);
        break;
    }

    nemo_file_list_free (selection);
}

static void
update_accept_sensitivity (AronnaxPicker *picker, GList *selection)
{
    gboolean sensitive = TRUE;
    guint n_files, n_containers;

    if (picker->accept_button == NULL) {
        return;
    }

    count_selection (selection, &n_files, &n_containers);

    switch (picker->mode) {
    case ARONNAX_PICKER_OPEN:
        sensitive = (n_files == 0 && n_containers == 1) ||
                    (n_files >= 1 && (picker->multiple || n_files == 1));
        break;
    case ARONNAX_PICKER_SAVE: {
        const gchar *name = gtk_entry_get_text (GTK_ENTRY (picker->name_entry));
        sensitive = name != NULL && name[0] != '\0';
        break;
    }
    case ARONNAX_PICKER_OPEN_FOLDER:
        /* Without a selection the current folder is picked. */
        sensitive = picker->multiple || n_containers <= 1;
        break;
    case ARONNAX_PICKER_SAVE_FILES:
        sensitive = n_containers <= 1;
        break;
    }

    gtk_widget_set_sensitive (picker->accept_button, sensitive);
}

static void
refilter (AronnaxPicker *picker)
{
    NemoView *view = picker_get_view (picker);

    if (view != NULL) {
        nemo_view_refilter (view);
    }
}

/* ------------------------------------------------------------------------ */
/* UI */

static void
on_accept_clicked (GtkButton *button, AronnaxPicker *picker)
{
    accept (picker);
}

static void
on_cancel_clicked (GtkButton *button, AronnaxPicker *picker)
{
    aronnax_picker_cancel (picker);
}

static void
on_name_activate (GtkEntry *entry, AronnaxPicker *picker)
{
    accept (picker);
}

static void
on_name_changed (GtkEditable *editable, AronnaxPicker *picker)
{
    update_accept_sensitivity (picker, NULL);
}

static void
on_filter_changed (GtkComboBox *combo, AronnaxPicker *picker)
{
    picker->current_filter = gtk_combo_box_get_active (combo);
    refilter (picker);
}

static void
on_window_destroy (GtkWidget *widget, AronnaxPicker *picker)
{
    /* The window's own teardown still runs after this. */
    g_signal_handlers_disconnect_by_data (widget, picker);
    g_object_set_data (G_OBJECT (widget), PICKER_KEY, NULL);

    picker->window = NULL;
    picker_finish (picker, ARONNAX_PICKER_RESPONSE_CANCEL, NULL);
}

static gboolean
on_window_delete (GtkWidget *widget, GdkEvent *event, AronnaxPicker *picker)
{
    save_picker_size (picker->window);
    return GDK_EVENT_PROPAGATE;
}

static gboolean
on_window_key_press (GtkWidget *widget, GdkEventKey *event, AronnaxPicker *picker)
{
    GtkWidget *focus;

    if (event->keyval != GDK_KEY_Escape ||
        (event->state & gtk_accelerator_get_default_mod_mask ()) != 0) {
        return GDK_EVENT_PROPAGATE;
    }

    /* Let Escape leave the location entry or clear the type-ahead filter
     * first; it only cancels the picker from the file list itself. */
    focus = gtk_window_get_focus (GTK_WINDOW (widget));
    if (focus != NULL && GTK_IS_ENTRY (focus) && focus != picker->name_entry) {
        return GDK_EVENT_PROPAGATE;
    }

    aronnax_picker_cancel (picker);
    return GDK_EVENT_STOP;
}

static void
on_loading_uri (NemoWindow *window, const gchar *uri, AronnaxPicker *picker)
{
    /* The previous folder's selection is stale once we navigate. */
    update_accept_sensitivity (picker, NULL);
}

static void
on_title_changed (GObject *object, GParamSpec *pspec, AronnaxPicker *picker)
{
    /* NemoWindow retitles itself on every navigation; keep the app's title,
     * with the folder name after it. */
    const gchar *title = gtk_window_get_title (GTK_WINDOW (object));

    if (picker->title == NULL || title == NULL || g_str_has_prefix (title, picker->title)) {
        return;
    }

    g_autofree gchar *full = g_strdup_printf ("%s — %s", picker->title, title);
    g_signal_handler_block (object, picker->title_handler);
    gtk_window_set_title (GTK_WINDOW (object), full);
    g_signal_handler_unblock (object, picker->title_handler);
}

static void
set_transient_parent (AronnaxPicker *picker)
{
    GdkWindow *gdk_window = gtk_widget_get_window (GTK_WIDGET (picker->window));
    const gchar *handle = picker->parent_handle;

    if (gdk_window == NULL || handle == NULL || handle[0] == '\0') {
        return;
    }

#ifdef GDK_WINDOWING_WAYLAND
    if (g_str_has_prefix (handle, "wayland:") && GDK_IS_WAYLAND_WINDOW (gdk_window)) {
        if (!gdk_wayland_window_set_transient_for_exported (gdk_window, (gchar *) handle + strlen ("wayland:"))) {
            g_warning ("Could not set parent window %s", handle);
        }
        return;
    }
#endif
#ifdef GDK_WINDOWING_X11
    if (g_str_has_prefix (handle, "x11:") && GDK_IS_X11_DISPLAY (gdk_window_get_display (gdk_window))) {
        gulong xid = strtoul (handle + strlen ("x11:"), NULL, 16);
        GdkWindow *foreign = gdk_x11_window_foreign_new_for_display (gdk_window_get_display (gdk_window), xid);

        if (foreign != NULL) {
            gdk_window_set_transient_for (gdk_window, foreign);
            g_object_unref (foreign);
        }
    }
#endif
}

static void
on_window_realize (GtkWidget *widget, AronnaxPicker *picker)
{
    set_transient_parent (picker);
}

static const gchar *
default_accept_label (AronnaxPickerMode mode)
{
    switch (mode) {
    case ARONNAX_PICKER_OPEN:
        return _("_Open");
    case ARONNAX_PICKER_OPEN_FOLDER:
        return _("_Select");
    case ARONNAX_PICKER_SAVE:
    case ARONNAX_PICKER_SAVE_FILES:
        return _("_Save");
    }

    return _("_Open");
}

static GtkWidget *
build_bar (AronnaxPicker *picker)
{
    GtkWidget *bar, *cancel;

    bar = gtk_action_bar_new ();
    gtk_style_context_add_class (gtk_widget_get_style_context (bar), "aronnax-picker-bar");

    if (picker->mode == ARONNAX_PICKER_SAVE) {
        GtkWidget *label = gtk_label_new_with_mnemonic (_("_Name:"));

        picker->name_entry = gtk_entry_new ();
        gtk_widget_set_hexpand (picker->name_entry, TRUE);
        gtk_entry_set_activates_default (GTK_ENTRY (picker->name_entry), FALSE);
        gtk_label_set_mnemonic_widget (GTK_LABEL (label), picker->name_entry);

        if (picker->current_name != NULL) {
            gtk_entry_set_text (GTK_ENTRY (picker->name_entry), picker->current_name);
        }

        g_signal_connect (picker->name_entry, "activate", G_CALLBACK (on_name_activate), picker);
        g_signal_connect (picker->name_entry, "changed", G_CALLBACK (on_name_changed), picker);

        gtk_action_bar_pack_start (GTK_ACTION_BAR (bar), label);
        gtk_action_bar_pack_start (GTK_ACTION_BAR (bar), picker->name_entry);
        /* An action bar doesn't expand its children; centre widgets do. */
        gtk_widget_set_size_request (picker->name_entry, 420, -1);
    }

    if (picker->mode == ARONNAX_PICKER_SAVE_FILES && picker->save_names != NULL) {
        g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func (g_free);
        g_autofree gchar *text = NULL;
        g_autofree gchar *tooltip = NULL;
        GtkWidget *label;

        for (gint i = 0; picker->save_names[i] != NULL; i++) {
            g_ptr_array_add (names, g_filename_display_name (picker->save_names[i]));
        }
        g_ptr_array_add (names, NULL);

        text = g_strjoinv (", ", (gchar **) names->pdata);
        tooltip = g_strjoinv ("\n", (gchar **) names->pdata);

        label = gtk_label_new (text);
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars (GTK_LABEL (label), 60);
        gtk_widget_set_tooltip_text (label, tooltip);
        gtk_action_bar_pack_start (GTK_ACTION_BAR (bar), label);
    }

    if (picker->filters->len > 0 && picker->mode != ARONNAX_PICKER_OPEN_FOLDER) {
        gboolean has_all = FALSE;

        picker->filter_combo = gtk_combo_box_text_new ();

        for (guint i = 0; i < picker->filters->len; i++) {
            PickerFilter *filter = g_ptr_array_index (picker->filters, i);
            gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (picker->filter_combo), filter->name);
            has_all |= filter->matches_all;
        }

        /* Always offer a way to see everything. The entry sits past the
         * app's filters, so its index matches none of them: every file is
         * shown and the portal reports no current filter. */
        if (!has_all) {
            gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (picker->filter_combo), _("All files"));
        }

        gtk_combo_box_set_active (GTK_COMBO_BOX (picker->filter_combo), MAX (picker->current_filter, 0));
        g_signal_connect (picker->filter_combo, "changed", G_CALLBACK (on_filter_changed), picker);
        gtk_action_bar_pack_start (GTK_ACTION_BAR (bar), picker->filter_combo);
    }

    picker->accept_button = gtk_button_new_with_mnemonic (picker->accept_label != NULL ?
                                                          picker->accept_label :
                                                          default_accept_label (picker->mode));
    gtk_style_context_add_class (gtk_widget_get_style_context (picker->accept_button),
                                 GTK_STYLE_CLASS_SUGGESTED_ACTION);
    g_signal_connect (picker->accept_button, "clicked", G_CALLBACK (on_accept_clicked), picker);
    gtk_action_bar_pack_end (GTK_ACTION_BAR (bar), picker->accept_button);

    cancel = gtk_button_new_with_mnemonic (_("_Cancel"));
    g_signal_connect (cancel, "clicked", G_CALLBACK (on_cancel_clicked), picker);
    gtk_action_bar_pack_end (GTK_ACTION_BAR (bar), cancel);

    gtk_widget_show_all (bar);
    return bar;
}

static gboolean
focus_name_entry (gpointer data)
{
    AronnaxPicker *picker = data;
    const gchar *text;
    const gchar *dot;

    if (picker->window == NULL || picker->name_entry == NULL) {
        g_object_unref (picker);
        return G_SOURCE_REMOVE;
    }

    gtk_widget_grab_focus (picker->name_entry);

    /* Select the name without its extension, like other save dialogs. */
    text = gtk_entry_get_text (GTK_ENTRY (picker->name_entry));
    dot = strrchr (text, '.');
    gtk_editable_select_region (GTK_EDITABLE (picker->name_entry), 0,
                                dot != NULL && dot != text ? g_utf8_pointer_to_offset (text, dot) : -1);

    g_object_unref (picker);
    return G_SOURCE_REMOVE;
}

/* Opens the window at @location, or at the closest parent that can be shown:
 * apps pass the folder they used last, which may be gone by now, and a new
 * window that can't load its first folder closes itself. Falls back to the home
 * folder when nothing below the root is left. */
typedef struct {
    AronnaxPicker *picker;
    GFile *location;
    gboolean from_home;    /* already fell back to the home folder */
    gboolean timed_out;    /* the window was opened without waiting */
    GCancellable *cancellable;
    guint timeout_id;
} StartCheck;

static void check_start_location (AronnaxPicker *picker, GFile *location, gboolean from_home);

static void
open_window_at (AronnaxPicker *picker, GFile *location)
{
    navigate_to (picker, location);
    update_accept_sensitivity (picker, NULL);
    gtk_window_present (GTK_WINDOW (picker->window));

    if (picker->name_entry != NULL) {
        focus_name_entry (g_object_ref (picker));
    }
}

static gboolean
start_check_timed_out (gpointer data)
{
    StartCheck *check = data;

    check->timeout_id = 0;
    check->timed_out = TRUE;

    /* This doesn't interrupt a query stuck on a dead mount, so don't wait for
     * its answer: let the window show that it is loading. */
    g_cancellable_cancel (check->cancellable);

    if (check->picker->window != NULL) {
        open_window_at (check->picker, check->location);
    }

    return G_SOURCE_REMOVE;
}

static void
start_checked (GObject *source, GAsyncResult *result, gpointer data)
{
    StartCheck *check = data;
    AronnaxPicker *picker = check->picker;
    g_autoptr(GFileInfo) info = g_file_query_info_finish (G_FILE (source), result, NULL);

    g_clear_handle_id (&check->timeout_id, g_source_remove);

    if (picker->window != NULL && !check->timed_out) {
        if (info != NULL &&
            g_file_info_get_file_type (info) == G_FILE_TYPE_DIRECTORY &&
            g_file_info_get_attribute_boolean (info, G_FILE_ATTRIBUTE_ACCESS_CAN_READ) &&
            g_file_info_get_attribute_boolean (info, G_FILE_ATTRIBUTE_ACCESS_CAN_EXECUTE)) {
            open_window_at (picker, check->location);
        } else {
            g_autoptr(GFile) parent = g_file_get_parent (check->location);

            /* The root folder is no help to find anything. */
            if (parent != NULL && g_file_has_parent (parent, NULL)) {
                check_start_location (picker, parent, check->from_home);
            } else if (!check->from_home) {
                g_autoptr(GFile) home = g_file_new_for_path (g_get_home_dir ());
                check_start_location (picker, home, TRUE);
            } else {
                g_autoptr(GFile) root = g_file_new_for_path ("/");
                open_window_at (picker, root);
            }
        }
    }

    g_object_unref (check->picker);
    g_object_unref (check->location);
    g_object_unref (check->cancellable);
    g_free (check);
}

static void
check_start_location (AronnaxPicker *picker, GFile *location, gboolean from_home)
{
    StartCheck *check = g_new0 (StartCheck, 1);

    check->picker = g_object_ref (picker);
    check->location = g_object_ref (location);
    check->from_home = from_home;
    check->cancellable = g_cancellable_new ();
    check->timeout_id = g_timeout_add (START_CHECK_TIMEOUT_MS, start_check_timed_out, check);

    g_file_query_info_async (location,
                             G_FILE_ATTRIBUTE_STANDARD_TYPE ","
                             G_FILE_ATTRIBUTE_ACCESS_CAN_READ ","
                             G_FILE_ATTRIBUTE_ACCESS_CAN_EXECUTE,
                             G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT,
                             check->cancellable, start_checked, check);
}

void
aronnax_picker_show (AronnaxPicker *picker)
{
    NemoApplication *app = nemo_application_get_singleton ();
    GtkWidget *grid;

    g_return_if_fail (picker->window == NULL && !picker->finished);

    picker->window = nemo_application_create_window (app, gdk_screen_get_default ());
    g_object_set_data (G_OBJECT (picker->window), PICKER_KEY, picker);
    /* Stays set until the window is gone, unlike PICKER_KEY. */
    g_object_set_data (G_OBJECT (picker->window), PICKER_WINDOW_KEY, GINT_TO_POINTER (TRUE));
    apply_picker_size (picker->window);

    /* NemoWindow's content is a vertical grid; the bar goes at the bottom. */
    grid = gtk_bin_get_child (GTK_BIN (picker->window));
    gtk_container_add (GTK_CONTAINER (grid), build_bar (picker));

    if (picker->title != NULL) {
        gtk_window_set_title (GTK_WINDOW (picker->window), picker->title);
    }

    if (picker->modal && picker->parent_handle != NULL) {
        gtk_window_set_modal (GTK_WINDOW (picker->window), TRUE);
    }

    picker->title_handler = g_signal_connect (picker->window, "notify::title",
                                              G_CALLBACK (on_title_changed), picker);
    g_signal_connect (picker->window, "destroy",
                      G_CALLBACK (on_window_destroy), picker);
    g_signal_connect (picker->window, "delete-event",
                      G_CALLBACK (on_window_delete), picker);
    g_signal_connect (picker->window, "loading-uri", G_CALLBACK (on_loading_uri), picker);
    g_signal_connect (picker->window, "key-press-event", G_CALLBACK (on_window_key_press), picker);
    g_signal_connect_after (picker->window, "realize", G_CALLBACK (on_window_realize), picker);

    if (picker->start_location != NULL) {
        check_start_location (picker, picker->start_location, FALSE);
    } else {
        g_autoptr(GFile) home = g_file_new_for_path (g_get_home_dir ());
        check_start_location (picker, home, TRUE);
    }
}

/* ------------------------------------------------------------------------ */
/* Hooks for the views */

AronnaxPicker *
aronnax_picker_for_window (GtkWindow *window)
{
    if (window == NULL) {
        return NULL;
    }

    return g_object_get_data (G_OBJECT (window), PICKER_KEY);
}

gboolean
aronnax_picker_should_show_file (GtkWindow *window, NemoFile *file)
{
    AronnaxPicker *picker = aronnax_picker_for_window (window);

    if (picker == NULL || file_is_container (file)) {
        return TRUE;
    }

    if (picker->mode == ARONNAX_PICKER_OPEN_FOLDER) {
        return FALSE;
    }

    if (picker->current_filter >= 0 && picker->current_filter < (gint) picker->filters->len) {
        return filter_matches (g_ptr_array_index (picker->filters, picker->current_filter), file);
    }

    return TRUE;
}

gboolean
aronnax_picker_handle_activation (GtkWindow *window, GList *files)
{
    AronnaxPicker *picker = aronnax_picker_for_window (window);
    gboolean all_containers = TRUE;

    if (files == NULL) {
        return FALSE;
    }

    if (picker == NULL) {
        /* A picker that is done but not destroyed yet must not open anything. */
        return aronnax_picker_is_picker_window (window);
    }

    for (GList *l = files; l != NULL; l = l->next) {
        if (!file_is_container (l->data)) {
            all_containers = FALSE;
            break;
        }
    }

    /* Folders keep opening as usual. */
    if (all_containers) {
        return FALSE;
    }

    switch (picker->mode) {
    case ARONNAX_PICKER_OPEN:
        accept_files (picker, files, FALSE);
        break;

    case ARONNAX_PICKER_SAVE:
        for (GList *l = files; l != NULL; l = l->next) {
            if (!file_is_container (l->data)) {
                g_autofree gchar *name = get_file_name (l->data);
                gtk_entry_set_text (GTK_ENTRY (picker->name_entry), name);
                accept_save (picker);
                break;
            }
        }
        break;

    case ARONNAX_PICKER_OPEN_FOLDER:
    case ARONNAX_PICKER_SAVE_FILES:
        break;
    }

    return TRUE;
}

void
aronnax_picker_selection_changed (GtkWindow *window, GList *selection)
{
    AronnaxPicker *picker = aronnax_picker_for_window (window);

    if (picker == NULL) {
        return;
    }

    if (picker->mode == ARONNAX_PICKER_SAVE && selection != NULL && selection->next == NULL &&
        !file_is_container (selection->data)) {
        g_autofree gchar *name = get_file_name (selection->data);
        gtk_entry_set_text (GTK_ENTRY (picker->name_entry), name);
    }

    update_accept_sensitivity (picker, selection);
}

/* TRUE while the user is typing a file name: the view must not take focus
 * when a folder finishes loading. */
gboolean
aronnax_picker_keeps_focus (GtkWindow *window)
{
    AronnaxPicker *picker = aronnax_picker_for_window (window);

    return picker != NULL && picker->name_entry != NULL &&
           gtk_window_get_focus (window) == picker->name_entry;
}

/* TRUE for windows created as pickers, even after the picker has finished:
 * their size and maximized state must not overwrite the navigation window's. */
gboolean
aronnax_picker_is_picker_window (GtkWindow *window)
{
    return window != NULL && g_object_get_data (G_OBJECT (window), PICKER_WINDOW_KEY) != NULL;
}
