/* aronnax-picker.h - file picker mode for Aronnax windows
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
 */

#ifndef ARONNAX_PICKER_H
#define ARONNAX_PICKER_H

#include <gtk/gtk.h>
#include <libnemo-private/nemo-file.h>

G_BEGIN_DECLS

typedef enum {
    ARONNAX_PICKER_OPEN,
    ARONNAX_PICKER_OPEN_FOLDER,
    ARONNAX_PICKER_SAVE,
    ARONNAX_PICKER_SAVE_FILES,
} AronnaxPickerMode;

typedef enum {
    ARONNAX_PICKER_RESPONSE_OK = 0,
    ARONNAX_PICKER_RESPONSE_CANCEL = 1,
} AronnaxPickerResponse;

#define ARONNAX_TYPE_PICKER (aronnax_picker_get_type ())
G_DECLARE_FINAL_TYPE (AronnaxPicker, aronnax_picker, ARONNAX, PICKER, GObject)

AronnaxPicker *aronnax_picker_new                (AronnaxPickerMode mode);

void           aronnax_picker_set_title          (AronnaxPicker *picker, const gchar *title);
void           aronnax_picker_set_accept_label   (AronnaxPicker *picker, const gchar *label);
void           aronnax_picker_set_multiple       (AronnaxPicker *picker, gboolean multiple);
void           aronnax_picker_set_modal          (AronnaxPicker *picker, gboolean modal);
void           aronnax_picker_set_current_name   (AronnaxPicker *picker, const gchar *name);
/* SAVE_FILES: names (in filename encoding) the app is going to create, shown to
 * the user and checked for files they would replace. */
void           aronnax_picker_set_save_names     (AronnaxPicker *picker, const gchar *const *names);
/* The window opens in the closest existing parent if @location is gone. */
void           aronnax_picker_set_start_location (AronnaxPicker *picker, GFile *location);
void           aronnax_picker_set_parent_handle  (AronnaxPicker *picker, const gchar *handle);

/* Adds a filter. @patterns are shell globs (matched case-insensitively against
 * the file name), @mime_types are content types (subtypes match too).
 * Returns the index of the new filter. */
gint           aronnax_picker_add_filter         (AronnaxPicker      *picker,
                                                  const gchar        *name,
                                                  const gchar *const *patterns,
                                                  const gchar *const *mime_types);
void           aronnax_picker_set_current_filter (AronnaxPicker *picker, gint index);
gint           aronnax_picker_get_current_filter (AronnaxPicker *picker);

/* Opens the picker window. "response" is emitted exactly once, after which the
 * window is gone. */
void           aronnax_picker_show               (AronnaxPicker *picker);
/* Closes the window and emits "response" with CANCEL, if not done yet. */
void           aronnax_picker_cancel             (AronnaxPicker *picker);

/* Valid once "response" was emitted with OK. For OPEN: the chosen files, for
 * OPEN_FOLDER: the chosen folder(s), for SAVE: the target file (which may not
 * exist), for SAVE_FILES: the chosen folder. All have a local path. Owned by
 * the picker. */
GList         *aronnax_picker_get_files          (AronnaxPicker *picker);

/* Hooks called from the views; they do nothing for non-picker windows. */
AronnaxPicker *aronnax_picker_for_window         (GtkWindow *window);
gboolean       aronnax_picker_should_show_file   (GtkWindow *window, NemoFile *file);
gboolean       aronnax_picker_handle_activation  (GtkWindow *window, GList *files);
void           aronnax_picker_selection_changed  (GtkWindow *window, GList *selection);
gboolean       aronnax_picker_keeps_focus        (GtkWindow *window);
gboolean       aronnax_picker_is_picker_window   (GtkWindow *window);

G_END_DECLS

#endif /* ARONNAX_PICKER_H */
