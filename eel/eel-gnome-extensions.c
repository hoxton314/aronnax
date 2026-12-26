/* -*- Mode: C; indent-tabs-mode: t; c-basic-offset: 8; tab-width: 8 -*- */

/* eel-gnome-extensions.c - implementation of new functions that operate on
                            gnome classes. Perhaps some of these should be
  			    rolled into gnome someday.

   Copyright (C) 1999, 2000, 2001 Eazel, Inc.

   The Gnome Library is free software; you can redistribute it and/or
   modify it under the terms of the GNU Library General Public License as
   published by the Free Software Foundation; either version 2 of the
   License, or (at your option) any later version.

   The Gnome Library is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Library General Public License for more details.

   You should have received a copy of the GNU Library General Public
   License along with the Gnome Library; see the file COPYING.LIB.  If not,
   write to the Free Software Foundation, Inc., 51 Franklin Street - Suite 500,
   Boston, MA 02110-1335, USA.

   Authors: Darin Adler <darin@eazel.com>
*/

#include <config.h>

#define GNOME_DESKTOP_USE_UNSTABLE_API

#include "eel-gnome-extensions.h"

#include <glib/gi18n-lib.h>
#include <gtk/gtk.h>

/* Adapted from gio - gdesktopappinfo.c - prepend_terminal_to_vector. Each one takes
 * a command as separate arguments after exec_arg. */
static const struct {
    const char *exec;
    const char *exec_arg;
} known_terminals[] = {
    { "xdg-terminal-exec", "" },
    { "alacritty", "-e" },
    { "color-xterm", "-e" },
    { "dtterm", "-e" },
    { "foot", "--" },
    { "ghostty", "-e" },
    { "gnome-terminal", "--" },
    { "kgx", "-e" },
    { "kitty", "--" },
    { "konsole", "-e" },
    { "lxterminal", "-e" },
    { "mate-terminal", "-x" },
    { "nxterm", "-e" },
    { "ptyxis", "--" },
    { "rxvt", "-e" },
    { "sakura", "-e" },
    { "st", "-e" },
    { "terminator", "-x" },
    { "terminology", "-e" },
    { "tilix", "-e" },
    { "velocitty", "--" },
    { "wezterm", "start --" },
    { "xfce4-terminal", "-x" },
    { "xterm", "-e" },
};

static void
append_words (GPtrArray   *argv,
              const gchar *words)
{
    gchar **split;
    gint i;

    if (!g_shell_parse_argv (words, NULL, &split, NULL)) {
        return;
    }

    for (i = 0; split[i] != NULL; i++) {
        g_ptr_array_add (argv, g_strdup (split[i]));
    }

    g_strfreev (split);
}

static const gchar *
get_known_exec_arg (const gchar *exec)
{
    g_autofree gchar *name = g_path_get_basename (exec);
    guint i;

    for (i = 0; i < G_N_ELEMENTS (known_terminals); i++) {
        if (g_strcmp0 (known_terminals[i].exec, name) == 0) {
            return known_terminals[i].exec_arg;
        }
    }

    return NULL;
}

static gboolean
append_configured_terminal (GPtrArray *argv)
{
    g_autoptr(GSettings) settings = g_settings_new ("org.cinnamon.desktop.default-applications.terminal");
    g_autoptr(GVariant) user_exec_arg = g_settings_get_user_value (settings, "exec-arg");
    g_autofree gchar *exec = g_settings_get_string (settings, "exec");
    g_autofree gchar *path = NULL;
    const gchar *exec_arg;

    append_words (argv, exec);
    if (argv->len == 0) {
        return FALSE;
    }

    path = g_find_program_in_path (argv->pdata[0]);
    exec_arg = get_known_exec_arg (argv->pdata[0]);

    /* exec-arg defaults to what gnome-terminal wants, so it only says something about
     * another terminal once it's set. An empty one is a terminal that can't be given
     * a command, like a wrapper script that only takes a folder to open. */
    if (exec_arg == NULL) {
        exec_arg = user_exec_arg != NULL ? g_variant_get_string (user_exec_arg, NULL) : "-e";
        if (*exec_arg == '\0') {
            exec_arg = NULL;
        }
    }

    if (path == NULL || exec_arg == NULL) {
        g_ptr_array_set_size (argv, 0);
        return FALSE;
    }

    append_words (argv, exec_arg);
    return TRUE;
}

static gboolean
append_installed_terminal (GPtrArray *argv)
{
    guint i;

    for (i = 0; i < G_N_ELEMENTS (known_terminals); i++) {
        g_autofree gchar *path = g_find_program_in_path (known_terminals[i].exec);

        if (path != NULL) {
            g_ptr_array_add (argv, g_strdup (known_terminals[i].exec));
            append_words (argv, known_terminals[i].exec_arg);
            return TRUE;
        }
    }

    return FALSE;
}

/* The command line follows the rules of the Exec key of desktop files. */
static gchar *
quote_command_line (GPtrArray *argv)
{
    GString *command_line = g_string_new (NULL);
    guint i;

    for (i = 0; i < argv->len; i++) {
        g_autofree gchar *quoted = g_shell_quote (argv->pdata[i]);

        if (i > 0) {
            g_string_append_c (command_line, ' ');
        }
        g_string_append (command_line, quoted);
    }

    g_string_replace (command_line, "%", "%%", 0);

    return g_string_free (command_line, FALSE);
}

gboolean
eel_gnome_open_terminal_on_screen (const gchar * const *command,
                                   GdkScreen           *screen,
                                   GError             **error)
{
    g_autoptr(GPtrArray) argv = g_ptr_array_new_with_free_func (g_free);
    g_autofree gchar *command_line = NULL;
    g_autofree gchar *name = NULL;
    g_autoptr(GAppInfo) app = NULL;
    g_autoptr(GdkAppLaunchContext) ctx = NULL;
    gint i;

    g_return_val_if_fail (command != NULL && command[0] != NULL, FALSE);
    g_return_val_if_fail (screen != NULL, FALSE);

    if (!append_configured_terminal (argv) && !append_installed_terminal (argv)) {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                             _("No terminal that can run a command was found."));
        return FALSE;
    }

    for (i = 0; command[i] != NULL; i++) {
        g_ptr_array_add (argv, g_strdup (command[i]));
    }

    command_line = quote_command_line (argv);
    name = g_path_get_basename (argv->pdata[0]);

    app = g_app_info_create_from_commandline (command_line, name, G_APP_INFO_CREATE_NONE, error);
    if (app == NULL) {
        return FALSE;
    }

    ctx = gdk_display_get_app_launch_context (gdk_screen_get_display (screen));
    gdk_app_launch_context_set_screen (ctx, screen);

    return g_app_info_launch (app, NULL, G_APP_LAUNCH_CONTEXT (ctx), error);
}
