/* aronnax-portal.c - xdg-desktop-portal FileChooser backend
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
 * Implements org.freedesktop.impl.portal.FileChooser on Aronnax's own bus
 * name (org.Aronnax); data/aronnax.portal tells xdg-desktop-portal about it.
 * Every request opens an AronnaxPicker window. The protocol is documented at
 * https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.impl.portal.FileChooser.html
 */

#include <config.h>

#include "aronnax-portal.h"
#include "aronnax-picker.h"
#include "aronnax-portal-generated.h"

static gchar *hidden_use_portal;

void
aronnax_portal_env_hide (void)
{
    const gchar *value = g_getenv ("GTK_USE_PORTAL");

    if (value == NULL) {
        return;
    }

    g_free (hidden_use_portal);
    hidden_use_portal = g_strdup (value);
    g_unsetenv ("GTK_USE_PORTAL");
}

void
aronnax_portal_env_restore (void)
{
    if (hidden_use_portal == NULL) {
        return;
    }

    g_setenv ("GTK_USE_PORTAL", hidden_use_portal, TRUE);
    g_clear_pointer (&hidden_use_portal, g_free);
}

#define PORTAL_RESPONSE_SUCCESS   0
#define PORTAL_RESPONSE_CANCELLED 1
#define PORTAL_RESPONSE_OTHER     2

typedef enum {
    METHOD_OPEN_FILE,
    METHOD_SAVE_FILE,
    METHOD_SAVE_FILES,
} Method;

struct _AronnaxPortal {
    GObject parent_instance;

    GDBusConnection *connection;
    AronnaxImplFileChooser *skeleton;
    guint filter_id;
};

G_DEFINE_TYPE (AronnaxPortal, aronnax_portal, G_TYPE_OBJECT)

/* One in-flight request: the picker window plus the Request object that lets
 * the caller close it. */
typedef struct {
    AronnaxPortal *portal;
    Method method;
    GDBusMethodInvocation *invocation;
    AronnaxImplRequest *request;
    AronnaxPicker *picker;
    GVariant *filters;        /* a(sa(us)) as passed in, or NULL */
    GVariant *choices;        /* a(ssa(ss)s) as passed in, or NULL */
    gchar **save_files;       /* SaveFiles: names to create */
    gboolean completed;
} Handle;

static void
handle_free (Handle *handle)
{
    if (handle->request != NULL) {
        g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (handle->request));
        g_object_unref (handle->request);
    }

    g_clear_object (&handle->invocation);
    g_clear_object (&handle->picker);
    g_clear_pointer (&handle->filters, g_variant_unref);
    g_clear_pointer (&handle->choices, g_variant_unref);
    g_strfreev (handle->save_files);
    g_free (handle);
}

static void
complete (Handle *handle, guint response, GVariant *results)
{
    g_autoptr(GVariant) owned = g_variant_ref_sink (results);

    if (handle->completed) {
        return;
    }

    handle->completed = TRUE;

    switch (handle->method) {
    case METHOD_OPEN_FILE:
        aronnax_impl_file_chooser_complete_open_file (handle->portal->skeleton, handle->invocation,
                                                      response, owned);
        break;
    case METHOD_SAVE_FILE:
        aronnax_impl_file_chooser_complete_save_file (handle->portal->skeleton, handle->invocation,
                                                      response, owned);
        break;
    case METHOD_SAVE_FILES:
        aronnax_impl_file_chooser_complete_save_files (handle->portal->skeleton, handle->invocation,
                                                       response, owned);
        break;
    }
}

static GVariant *
empty_results (void)
{
    GVariantBuilder builder;

    g_variant_builder_init (&builder, G_VARIANT_TYPE_VARDICT);
    return g_variant_builder_end (&builder);
}

/* Echo each choice's default back; Aronnax doesn't show extra widgets yet, so
 * apps get the value they asked for. An empty default leaves the pick to us: take
 * the first option, or "false" for a choice without options (a check box). */
static GVariant *
choices_results (GVariant *choices)
{
    GVariantBuilder builder;
    GVariantIter iter;
    const gchar *id, *label, *selected;
    GVariant *options;

    g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(ss)"));

    if (choices != NULL) {
        g_variant_iter_init (&iter, choices);
        while (g_variant_iter_next (&iter, "(&s&s@a(ss)&s)", &id, &label, &options, &selected)) {
            if (selected[0] == '\0') {
                selected = "false";
                if (g_variant_n_children (options) > 0) {
                    g_variant_get_child (options, 0, "(&s&s)", &selected, NULL);
                }
            }

            g_variant_builder_add (&builder, "(ss)", id, selected);
            g_variant_unref (options);
        }
    }

    return g_variant_builder_end (&builder);
}

/* A file:// URI for anything with a local path. g_file_get_uri() can't be used:
 * with gvfs it turns a FUSE path (/run/user/.../gvfs/smb-share:...) back into
 * smb://..., which xdg-desktop-portal drops because apps cannot open it. */
static gchar *
file_to_uri (GFile *file)
{
    g_autofree gchar *path = g_file_get_path (file);

    if (path != NULL) {
        gchar *uri = g_filename_to_uri (path, NULL, NULL);

        if (uri != NULL) {
            return uri;
        }
    }

    return g_file_get_uri (file);
}

static void
on_picker_response (AronnaxPicker *picker, gint response, Handle *handle)
{
    GVariantBuilder results;
    GVariantBuilder uris;
    GList *files;

    if (response != ARONNAX_PICKER_RESPONSE_OK) {
        complete (handle, PORTAL_RESPONSE_CANCELLED, empty_results ());
        handle_free (handle);
        return;
    }

    files = aronnax_picker_get_files (picker);

    g_variant_builder_init (&uris, G_VARIANT_TYPE_STRING_ARRAY);

    if (handle->method == METHOD_SAVE_FILES) {
        GFile *folder = files != NULL ? files->data : NULL;

        for (gint i = 0; folder != NULL && handle->save_files != NULL && handle->save_files[i] != NULL; i++) {
            g_autoptr(GFile) child = g_file_get_child (folder, handle->save_files[i]);
            g_autofree gchar *uri = file_to_uri (child);

            g_variant_builder_add (&uris, "s", uri);
        }
    } else {
        for (GList *l = files; l != NULL; l = l->next) {
            g_autofree gchar *uri = file_to_uri (l->data);

            g_variant_builder_add (&uris, "s", uri);
        }
    }

    g_variant_builder_init (&results, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&results, "{sv}", "uris", g_variant_builder_end (&uris));
    g_variant_builder_add (&results, "{sv}", "choices", choices_results (handle->choices));

    if (handle->method == METHOD_OPEN_FILE) {
        g_variant_builder_add (&results, "{sv}", "writable", g_variant_new_boolean (TRUE));
    }

    if (handle->filters != NULL) {
        gint current = aronnax_picker_get_current_filter (picker);

        if (current >= 0 && current < (gint) g_variant_n_children (handle->filters)) {
            g_variant_builder_add (&results, "{sv}", "current_filter",
                                   g_variant_get_child_value (handle->filters, current));
        }
    }

    complete (handle, PORTAL_RESPONSE_SUCCESS, g_variant_builder_end (&results));
    handle_free (handle);
}

static gboolean
on_request_close (AronnaxImplRequest *request, GDBusMethodInvocation *invocation, Handle *handle)
{
    /* Completes the pending call with "cancelled" and frees @handle. */
    aronnax_impl_request_complete_close (request, invocation);
    aronnax_picker_cancel (handle->picker);
    return TRUE;
}

/* Adds one filter (sa(us)) to the picker; returns its index. */
static gint
add_filter (AronnaxPicker *picker, GVariant *filter)
{
    g_autoptr(GPtrArray) patterns = g_ptr_array_new_with_free_func (g_free);
    g_autoptr(GPtrArray) mimes = g_ptr_array_new_with_free_func (g_free);
    g_autoptr(GVariantIter) iter = NULL;
    const gchar *name, *value;
    guint32 type;

    g_variant_get (filter, "(&sa(us))", &name, &iter);

    while (g_variant_iter_next (iter, "(u&s)", &type, &value)) {
        g_ptr_array_add (type == 0 ? patterns : mimes, g_strdup (value));
    }

    g_ptr_array_add (patterns, NULL);
    g_ptr_array_add (mimes, NULL);

    return aronnax_picker_add_filter (picker, name,
                                      (const gchar *const *) patterns->pdata,
                                      (const gchar *const *) mimes->pdata);
}

static gboolean
filters_equal (GVariant *a, GVariant *b)
{
    return g_variant_equal (a, b);
}

static void
setup_filters (Handle *handle, GVariant *options)
{
    g_autoptr(GVariant) current = NULL;
    gint current_index = -1;

    g_variant_lookup (options, "filters", "@a(sa(us))", &handle->filters);
    g_variant_lookup (options, "current_filter", "@(sa(us))", &current);

    if (handle->filters != NULL) {
        GVariantIter iter;
        GVariant *filter;
        gint i = 0;

        g_variant_iter_init (&iter, handle->filters);
        while ((filter = g_variant_iter_next_value (&iter)) != NULL) {
            add_filter (handle->picker, filter);

            if (current != NULL && current_index < 0 && filters_equal (filter, current)) {
                current_index = i;
            }

            g_variant_unref (filter);
            i++;
        }
    }

    /* A current filter that isn't in the list is offered on its own. */
    if (current != NULL && current_index < 0) {
        GVariantBuilder builder;

        current_index = add_filter (handle->picker, current);

        g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(sa(us))"));
        if (handle->filters != NULL) {
            GVariantIter iter;
            GVariant *filter;

            g_variant_iter_init (&iter, handle->filters);
            while ((filter = g_variant_iter_next_value (&iter)) != NULL) {
                g_variant_builder_add_value (&builder, filter);
                g_variant_unref (filter);
            }
        }
        g_variant_builder_add_value (&builder, current);

        g_clear_pointer (&handle->filters, g_variant_unref);
        handle->filters = g_variant_ref_sink (g_variant_builder_end (&builder));
    }

    if (current_index >= 0) {
        aronnax_picker_set_current_filter (handle->picker, current_index);
    }
}

static GFile *
lookup_path (GVariant *options, const gchar *key)
{
    const gchar *path = NULL;

    if (g_variant_lookup (options, key, "^&ay", &path) && path != NULL && path[0] != '\0') {
        return g_file_new_for_path (path);
    }

    return NULL;
}

/* SaveFiles names are appended to the folder the user picks and must not lead
 * out of it. */
static gboolean
save_names_are_valid (gchar **names)
{
    for (gint i = 0; names[i] != NULL; i++) {
        if (names[i][0] == '\0' || strchr (names[i], G_DIR_SEPARATOR) != NULL ||
            strcmp (names[i], ".") == 0 || strcmp (names[i], "..") == 0) {
            return FALSE;
        }
    }

    return TRUE;
}

static Handle *
start_request (AronnaxPortal         *portal,
               Method                 method,
               AronnaxPickerMode      mode,
               GDBusMethodInvocation *invocation,
               const gchar           *object_path,
               const gchar           *parent_window,
               const gchar           *title,
               GVariant              *options)
{
    g_autoptr(GError) error = NULL;
    Handle *handle;
    const gchar *accept_label = NULL;
    gboolean modal = TRUE;

    handle = g_new0 (Handle, 1);
    handle->portal = portal;
    handle->method = method;
    handle->invocation = g_object_ref (invocation);
    handle->picker = aronnax_picker_new (mode);

    aronnax_picker_set_title (handle->picker, title);
    aronnax_picker_set_parent_handle (handle->picker, parent_window);

    if (g_variant_lookup (options, "accept_label", "&s", &accept_label)) {
        aronnax_picker_set_accept_label (handle->picker, accept_label);
    }

    g_variant_lookup (options, "modal", "b", &modal);
    aronnax_picker_set_modal (handle->picker, modal);

    g_variant_lookup (options, "choices", "@a(ssa(ss)s)", &handle->choices);

    handle->request = aronnax_impl_request_skeleton_new ();
    g_signal_connect (handle->request, "handle-close", G_CALLBACK (on_request_close), handle);

    if (!g_dbus_interface_skeleton_export (G_DBUS_INTERFACE_SKELETON (handle->request),
                                           g_dbus_method_invocation_get_connection (invocation),
                                           object_path, &error)) {
        g_warning ("Could not export request %s: %s", object_path, error->message);
        g_clear_object (&handle->request);
    }

    g_signal_connect (handle->picker, "response", G_CALLBACK (on_picker_response), handle);

    return handle;
}

static gboolean
handle_open_file (AronnaxImplFileChooser *object,
                  GDBusMethodInvocation  *invocation,
                  const gchar            *object_path,
                  const gchar            *app_id,
                  const gchar            *parent_window,
                  const gchar            *title,
                  GVariant               *options,
                  AronnaxPortal          *portal)
{
    g_autoptr(GFile) folder = NULL;
    gboolean directory = FALSE;
    gboolean multiple = FALSE;
    Handle *handle;

    g_variant_lookup (options, "directory", "b", &directory);
    g_variant_lookup (options, "multiple", "b", &multiple);

    handle = start_request (portal, METHOD_OPEN_FILE,
                            directory ? ARONNAX_PICKER_OPEN_FOLDER : ARONNAX_PICKER_OPEN,
                            invocation, object_path, parent_window, title, options);

    aronnax_picker_set_multiple (handle->picker, multiple);
    setup_filters (handle, options);

    folder = lookup_path (options, "current_folder");
    aronnax_picker_set_start_location (handle->picker, folder);

    aronnax_picker_show (handle->picker);
    return TRUE;
}

static gboolean
handle_save_file (AronnaxImplFileChooser *object,
                  GDBusMethodInvocation  *invocation,
                  const gchar            *object_path,
                  const gchar            *app_id,
                  const gchar            *parent_window,
                  const gchar            *title,
                  GVariant               *options,
                  AronnaxPortal          *portal)
{
    g_autoptr(GFile) folder = NULL;
    g_autoptr(GFile) file = NULL;
    const gchar *name = NULL;
    Handle *handle;

    handle = start_request (portal, METHOD_SAVE_FILE, ARONNAX_PICKER_SAVE,
                            invocation, object_path, parent_window, title, options);

    setup_filters (handle, options);

    folder = lookup_path (options, "current_folder");
    file = lookup_path (options, "current_file");

    if (file != NULL) {
        g_autoptr(GFile) parent = g_file_get_parent (file);
        g_autofree gchar *basename = g_file_get_basename (file);
        g_autofree gchar *display = g_filename_display_name (basename);

        aronnax_picker_set_start_location (handle->picker, parent != NULL ? parent : folder);
        aronnax_picker_set_current_name (handle->picker, display);
    } else {
        aronnax_picker_set_start_location (handle->picker, folder);

        if (g_variant_lookup (options, "current_name", "&s", &name)) {
            aronnax_picker_set_current_name (handle->picker, name);
        }
    }

    aronnax_picker_show (handle->picker);
    return TRUE;
}

static gboolean
handle_save_files (AronnaxImplFileChooser *object,
                   GDBusMethodInvocation  *invocation,
                   const gchar            *object_path,
                   const gchar            *app_id,
                   const gchar            *parent_window,
                   const gchar            *title,
                   GVariant               *options,
                   AronnaxPortal          *portal)
{
    g_autoptr(GFile) folder = NULL;
    g_autoptr(GVariant) files = NULL;
    Handle *handle;

    handle = start_request (portal, METHOD_SAVE_FILES, ARONNAX_PICKER_SAVE_FILES,
                            invocation, object_path, parent_window, title, options);

    if (g_variant_lookup (options, "files", "@aay", &files)) {
        handle->save_files = g_variant_dup_bytestring_array (files, NULL);

        if (!save_names_are_valid (handle->save_files)) {
            g_warning ("SaveFiles: %s asked for a file name with a path in it", app_id);
            complete (handle, PORTAL_RESPONSE_OTHER, empty_results ());
            handle_free (handle);
            return TRUE;
        }

        aronnax_picker_set_save_names (handle->picker, (const gchar *const *) handle->save_files);
    }

    folder = lookup_path (options, "current_folder");
    aronnax_picker_set_start_location (handle->picker, folder);

    aronnax_picker_show (handle->picker);
    return TRUE;
}

/* Answers Properties.GetAll for the FileChooser interface in GDBus's own
 * thread, so also while the main thread is blocked in GTK's startup. See
 * aronnax_portal_new() in aronnax-portal.h. */
static GDBusMessage *
answer_get_all (GDBusConnection *connection,
                GDBusMessage    *message,
                gboolean         incoming,
                gpointer         user_data)
{
    GDBusInterfaceSkeleton *skeleton = G_DBUS_INTERFACE_SKELETON (user_data);
    g_autoptr(GDBusMessage) reply = NULL;
    g_autoptr(GVariant) properties = NULL;
    g_autoptr(GError) error = NULL;
    const gchar *interface_name;

    if (!incoming ||
        g_dbus_message_get_message_type (message) != G_DBUS_MESSAGE_TYPE_METHOD_CALL ||
        (g_dbus_message_get_flags (message) & G_DBUS_MESSAGE_FLAGS_NO_REPLY_EXPECTED) != 0 ||
        g_strcmp0 (g_dbus_message_get_path (message), ARONNAX_PORTAL_OBJECT_PATH) != 0 ||
        g_strcmp0 (g_dbus_message_get_interface (message), "org.freedesktop.DBus.Properties") != 0 ||
        g_strcmp0 (g_dbus_message_get_member (message), "GetAll") != 0 ||
        g_strcmp0 (g_dbus_message_get_signature (message), "s") != 0) {
        return message;
    }

    g_variant_get (g_dbus_message_get_body (message), "(&s)", &interface_name);

    if (g_strcmp0 (interface_name, g_dbus_interface_skeleton_get_info (skeleton)->name) != 0) {
        return message;
    }

    properties = g_dbus_interface_skeleton_get_properties (skeleton);
    reply = g_dbus_message_new_method_reply (message);
    g_dbus_message_set_body (reply, g_variant_new ("(@a{sv})", properties));

    if (!g_dbus_connection_send_message (connection, reply, G_DBUS_SEND_MESSAGE_FLAGS_NONE, NULL, &error)) {
        g_warning ("Could not answer the file chooser portal's GetAll: %s", error->message);
    }

    g_object_unref (message);
    return NULL;
}

static void
aronnax_portal_finalize (GObject *object)
{
    AronnaxPortal *portal = ARONNAX_PORTAL (object);

    if (portal->filter_id != 0) {
        g_dbus_connection_remove_filter (portal->connection, portal->filter_id);
    }

    if (portal->skeleton != NULL) {
        g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (portal->skeleton));
        g_object_unref (portal->skeleton);
    }

    g_clear_object (&portal->connection);

    G_OBJECT_CLASS (aronnax_portal_parent_class)->finalize (object);
}

static void
aronnax_portal_class_init (AronnaxPortalClass *klass)
{
    G_OBJECT_CLASS (klass)->finalize = aronnax_portal_finalize;
}

static void
aronnax_portal_init (AronnaxPortal *portal)
{
}

AronnaxPortal *
aronnax_portal_new (GDBusConnection *connection, GError **error)
{
    AronnaxPortal *portal = g_object_new (ARONNAX_TYPE_PORTAL, NULL);

    portal->connection = g_object_ref (connection);
    portal->skeleton = aronnax_impl_file_chooser_skeleton_new ();

    g_signal_connect (portal->skeleton, "handle-open-file", G_CALLBACK (handle_open_file), portal);
    g_signal_connect (portal->skeleton, "handle-save-file", G_CALLBACK (handle_save_file), portal);
    g_signal_connect (portal->skeleton, "handle-save-files", G_CALLBACK (handle_save_files), portal);

    if (!g_dbus_interface_skeleton_export (G_DBUS_INTERFACE_SKELETON (portal->skeleton),
                                           connection, ARONNAX_PORTAL_OBJECT_PATH, error)) {
        g_object_unref (portal);
        return NULL;
    }

    portal->filter_id = g_dbus_connection_add_filter (connection, answer_get_all,
                                                      g_object_ref (portal->skeleton), g_object_unref);

    return portal;
}
