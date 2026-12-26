/* -*- Mode: C; indent-tabs-mode: t; c-basic-offset: 8; tab-width: 8 -*- */

/* nemo-file-undo-operations.c - Manages undo/redo of file operations
 *
 * Copyright (C) 2007-2011 Amos Brocco
 * Copyright (C) 2010, 2012 Red Hat, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street - Suite 500,
 * Boston, MA 02110-1335, USA.
 *
 * Authors: Amos Brocco <amos.brocco@gmail.com>
 *          Cosimo Cecchi <cosimoc@redhat.com>
 *
 */

#include <config.h>

#include "nemo-file-undo-operations.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <glib/gi18n.h>
#include <eel/eel-stock-dialogs.h>

#include "nemo-file-operations.h"
#include "nemo-file.h"
#include "nemo-file-changes-queue.h"
#include "nemo-file-undo-manager.h"

/* Since we use g_get_current_time for setting "orig_trash_time" in the undo
 * info, there are situations where the difference between this value and the
 * real deletion time can differ enough to make the rounding a difference of 1
 * second, failing the equality check. To make sure we avoid this, and to be
 * preventive, use 2 seconds epsilon.
 */
#define TRASH_TIME_EPSILON 2

#define HEAD(q) (g_queue_peek_head_link(q))

G_DEFINE_TYPE (NemoFileUndoInfo, nemo_file_undo_info, G_TYPE_OBJECT)

enum {
	PROP_OP_TYPE = 1,
	PROP_ITEM_COUNT,
	N_PROPERTIES
};

static GParamSpec *properties[N_PROPERTIES] = { NULL, };

struct _NemoFileUndoInfoDetails {
	NemoFileUndoOp op_type;
	guint count;		/* Number of items */

	GSimpleAsyncResult *apply_async_result;

	gchar *undo_label;
	gchar *redo_label;
	gchar *undo_description;
	gchar *redo_description;
};

/* description helpers */
static void
nemo_file_undo_info_init (NemoFileUndoInfo *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, NEMO_TYPE_FILE_UNDO_INFO,
						  NemoFileUndoInfoDetails);
	self->priv->apply_async_result = NULL;
}

static void
nemo_file_undo_info_get_property (GObject *object,
				      guint property_id,
				      GValue *value,
				      GParamSpec *pspec)
{
	NemoFileUndoInfo *self = NEMO_FILE_UNDO_INFO (object);

	switch (property_id) {
	case PROP_OP_TYPE:
		g_value_set_int (value, self->priv->op_type);
		break;
	case PROP_ITEM_COUNT:
		g_value_set_int (value, self->priv->count);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
		break;
	}
}

static void
nemo_file_undo_info_set_property (GObject *object,
				      guint property_id,
				      const GValue *value,
				      GParamSpec *pspec)
{
	NemoFileUndoInfo *self = NEMO_FILE_UNDO_INFO (object);

	switch (property_id) {
	case PROP_OP_TYPE:
		self->priv->op_type = g_value_get_int (value);
		break;
	case PROP_ITEM_COUNT:
		self->priv->count = g_value_get_int (value);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
		break;
	}
}

static void
nemo_file_redo_info_warn_redo (NemoFileUndoInfo *self,
				   GtkWindow *parent_window)
{
	g_critical ("Object %p of type %s does not implement redo_func!!", 
		    self, G_OBJECT_TYPE_NAME (self));
}

static void
nemo_file_undo_info_warn_undo (NemoFileUndoInfo *self,
				   GtkWindow *parent_window)
{
	g_critical ("Object %p of type %s does not implement undo_func!!", 
		    self, G_OBJECT_TYPE_NAME (self));
}

static void
nemo_file_undo_info_strings_func (NemoFileUndoInfo *self,
				      gchar **undo_label,
				      gchar **undo_description,
				      gchar **redo_label,
				      gchar **redo_description)
{
	if (undo_label != NULL) {
		*undo_label = g_strdup (_("Undo"));
	}
	if (undo_description != NULL) {
		*undo_description = g_strdup (_("Undo last action"));
	}

	if (redo_label != NULL) {
		*redo_label = g_strdup (_("Redo"));
	}
	if (redo_description != NULL) {
		*redo_description = g_strdup (_("Redo last undone action"));
	}
}

static void
nemo_file_undo_info_finalize (GObject *obj)
{
	NemoFileUndoInfo *self = NEMO_FILE_UNDO_INFO (obj);

	g_clear_object (&self->priv->apply_async_result);

	G_OBJECT_CLASS (nemo_file_undo_info_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_class_init (NemoFileUndoInfoClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_finalize;
	oclass->get_property = nemo_file_undo_info_get_property;
	oclass->set_property = nemo_file_undo_info_set_property;

	klass->undo_func = nemo_file_undo_info_warn_undo;
	klass->redo_func = nemo_file_redo_info_warn_redo;
	klass->strings_func = nemo_file_undo_info_strings_func;

	properties[PROP_OP_TYPE] =
		g_param_spec_int ("op-type",
				  "Undo info op type",
				  "Type of undo operation",
				  0, NEMO_FILE_UNDO_OP_NUM_TYPES - 1, 0,
				  G_PARAM_READWRITE |
				  G_PARAM_CONSTRUCT_ONLY);
	properties[PROP_ITEM_COUNT] =
		g_param_spec_int ("item-count",
				  "Number of items",
				  "Number of items",
				  0, G_MAXINT, 0,
				  G_PARAM_READWRITE |
				  G_PARAM_CONSTRUCT_ONLY);

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoDetails));
	g_object_class_install_properties (oclass, N_PROPERTIES, properties);
}

static NemoFileUndoOp
nemo_file_undo_info_get_op_type (NemoFileUndoInfo *self)
{
	return self->priv->op_type;
}

void
nemo_file_undo_info_apply_async (NemoFileUndoInfo *self,
				     gboolean undo,
				     GtkWindow *parent_window,
				     GAsyncReadyCallback callback,
				     gpointer user_data)
{
	g_assert (self->priv->apply_async_result == NULL);

	self->priv->apply_async_result = 
		g_simple_async_result_new (G_OBJECT (self),
					   callback, user_data,
					   nemo_file_undo_info_apply_async);

	if (undo) {
		NEMO_FILE_UNDO_INFO_CLASS (G_OBJECT_GET_CLASS (self))->undo_func (self, parent_window);
	} else {
		NEMO_FILE_UNDO_INFO_CLASS (G_OBJECT_GET_CLASS (self))->redo_func (self, parent_window);
	}
}

typedef struct {
	gboolean success;
	gboolean user_cancel;
} FileUndoInfoOpRes;

static void
file_undo_info_op_res_free (gpointer data)
{
	g_free (data);
}

gboolean
nemo_file_undo_info_apply_finish (NemoFileUndoInfo *self,
				      GAsyncResult *res,
				      gboolean *user_cancel,
				      GError **error)
{
	FileUndoInfoOpRes *op_res;

	if (g_simple_async_result_propagate_error (G_SIMPLE_ASYNC_RESULT (res), error)) {
		return FALSE;
	}

	op_res = g_simple_async_result_get_op_res_gpointer (G_SIMPLE_ASYNC_RESULT (res));
	*user_cancel = op_res->user_cancel;

	return op_res->success;
}

void
nemo_file_undo_info_get_strings (NemoFileUndoInfo *self,
				     gchar **undo_label,
				     gchar **undo_description,
				     gchar **redo_label,
				     gchar **redo_description)
{
	return NEMO_FILE_UNDO_INFO_CLASS (G_OBJECT_GET_CLASS (self))->strings_func (self,
											undo_label, undo_description,
											redo_label, redo_description);
}

static void
file_undo_info_complete_apply (NemoFileUndoInfo *self,
			       gboolean success,
			       gboolean user_cancel)
{
	FileUndoInfoOpRes *op_res = g_new0 (FileUndoInfoOpRes, 1);

	op_res->user_cancel = user_cancel;
	op_res->success = success;


	g_simple_async_result_set_op_res_gpointer (self->priv->apply_async_result, op_res,
						   file_undo_info_op_res_free);
	g_simple_async_result_complete_in_idle (self->priv->apply_async_result);

	g_clear_object (&self->priv->apply_async_result);
}

static void
file_undo_info_transfer_callback (GHashTable * debuting_uris,
				  gboolean success,
                                  gpointer user_data)
{
	NemoFileUndoInfo *self = user_data;

	/* TODO: we need to forward the cancelled state from 
	 * the file operation to the file undo info object.
	 */
	file_undo_info_complete_apply (self, success, FALSE);
}

static void
file_undo_info_operation_callback (NemoFile * file,
				   GFile * result_location,
				   GError * error,
				   gpointer user_data)
{
	NemoFileUndoInfo *self = user_data;

	file_undo_info_complete_apply (self, (error == NULL),
				       g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
}

static void
file_undo_info_delete_callback (GHashTable *debuting_uris,
                                gboolean user_cancel,
                                gpointer user_data)
{
	NemoFileUndoInfo *self = user_data;

	file_undo_info_complete_apply (self,
				       !user_cancel,
				       user_cancel);
}

/* copy/move/duplicate/link/restore from trash */
G_DEFINE_TYPE (NemoFileUndoInfoExt, nemo_file_undo_info_ext, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoExtDetails {
	GFile *src_dir;
	GFile *dest_dir;
	GQueue *sources;	 /* The selected items, for redo */
	GQueue *origins;	 /* Where each of the destinations came from */
	GQueue *destinations;
	GQueue *merged_dirs;	 /* NemoFileOperationsDir, contents first */
};

static char *
ext_get_first_short_name (GQueue *files)
{
	GFile *first_file;

	first_file = g_queue_peek_head (files);

	return first_file != NULL ? g_file_get_basename (first_file) : NULL;
}

static void
ext_strings_func (NemoFileUndoInfo *info,
		  gchar **undo_label,
		  gchar **undo_description,
		  gchar **redo_label,
		  gchar **redo_description)
{
	NemoFileUndoInfoExt *self = NEMO_FILE_UNDO_INFO_EXT (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);
	/* A merged folder is redone as one item, but undone as several */
	gint undo_count = g_queue_get_length (self->priv->destinations);
	gint redo_count = g_queue_get_length (self->priv->sources);
	gchar *target_name, *source_name, *source, *destination;

	source = g_file_get_parse_name (self->priv->src_dir);
	destination = g_file_get_parse_name (self->priv->dest_dir);
	target_name = ext_get_first_short_name (self->priv->destinations);
	source_name = ext_get_first_short_name (self->priv->sources);

	if (op_type == NEMO_FILE_UNDO_OP_MOVE) {
		if (undo_count > 1) {
			*undo_description = g_strdup_printf (ngettext ("Move %d item back to '%s'",
								       "Move %d items back to '%s'", undo_count),
							     undo_count, source);
			*undo_label = g_strdup_printf (ngettext ("_Undo Move %d item",
								 "_Undo Move %d items", undo_count),
						       undo_count);
		} else {
			*undo_description = g_strdup_printf (_("Move '%s' back to '%s'"), target_name, source);
			*undo_label = g_strdup (_("_Undo Move"));
		}
		if (redo_count > 1) {
			*redo_description = g_strdup_printf (ngettext ("Move %d item to '%s'",
								       "Move %d items to '%s'", redo_count),
							     redo_count, destination);
			*redo_label = g_strdup_printf (ngettext ("_Redo Move %d item",
								 "_Redo Move %d items", redo_count),
						       redo_count);
		} else {
			*redo_description = g_strdup_printf (_("Move '%s' to '%s'"), source_name, destination);
			*redo_label = g_strdup (_("_Redo Move"));
		}
	} else if (op_type == NEMO_FILE_UNDO_OP_RESTORE_FROM_TRASH)  {
		*undo_label = g_strdup (_("_Undo Restore from Trash"));
		*redo_label = g_strdup (_("_Redo Restore from Trash"));

		if (undo_count > 1) {
			*undo_description = g_strdup_printf (ngettext ("Move %d item back to trash",
								       "Move %d items back to trash", undo_count),
							     undo_count);
		} else {
			*undo_description = g_strdup_printf (_("Move '%s' back to trash"), target_name);
		}
		if (redo_count > 1) {
			*redo_description = g_strdup_printf (ngettext ("Restore %d item from trash",
								       "Restore %d items from trash", redo_count),
							     redo_count);
		} else {
			*redo_description = g_strdup_printf (_("Restore '%s' from trash"), target_name);
		}
	} else if (op_type == NEMO_FILE_UNDO_OP_COPY || op_type == NEMO_FILE_UNDO_OP_DUPLICATE) {
		gboolean duplicate = op_type == NEMO_FILE_UNDO_OP_DUPLICATE;

		if (undo_count > 1) {
			*undo_description = g_strdup_printf (ngettext ("Move %d item to trash",
								       "Move %d items to trash", undo_count),
							     undo_count);
			*undo_label = g_strdup_printf (duplicate ?
						       ngettext ("_Undo Duplicate %d item",
								 "_Undo Duplicate %d items", undo_count) :
						       ngettext ("_Undo Copy %d item",
								 "_Undo Copy %d items", undo_count),
						       undo_count);
		} else {
			*undo_description = g_strdup_printf (_("Move '%s' to trash"), target_name);
			*undo_label = g_strdup (duplicate ? _("_Undo Duplicate") : _("_Undo Copy"));
		}
		if (redo_count > 1) {
			*redo_description = g_strdup_printf (duplicate ?
							     ngettext ("Duplicate %d item in '%s'",
								       "Duplicate %d items in '%s'", redo_count) :
							     ngettext ("Copy %d item to '%s'",
								       "Copy %d items to '%s'", redo_count),
							     redo_count, destination);
			*redo_label = g_strdup_printf (duplicate ?
						       ngettext ("_Redo Duplicate %d item",
								 "_Redo Duplicate %d items", redo_count) :
						       ngettext ("_Redo Copy %d item",
								 "_Redo Copy %d items", redo_count),
						       redo_count);
		} else {
			*redo_description = g_strdup_printf (duplicate ? _("Duplicate '%s' in '%s'") : _("Copy '%s' to '%s'"),
							     source_name, destination);
			*redo_label = g_strdup (duplicate ? _("_Redo Duplicate") : _("_Redo Copy"));
		}
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_LINK) {
		*undo_label = g_strdup (_("_Undo Create Link"));
		*redo_label = g_strdup (_("_Redo Create Link"));

		if (undo_count > 1) {
			*undo_description = g_strdup_printf (ngettext ("Delete links to %d item",
								       "Delete links to %d items", undo_count),
							     undo_count);
			*redo_description = g_strdup_printf (ngettext ("Create links to %d item",
								       "Create links to %d items", redo_count),
							     redo_count);
		} else {
			*undo_description = g_strdup_printf (_("Delete link to '%s'"), source_name);
			*redo_description = g_strdup_printf (_("Create link to '%s'"), source_name);
		}
	} else {
		g_assert_not_reached ();
	}

	g_free (target_name);
	g_free (source_name);
	g_free (source);
	g_free (destination);
}

static void
ext_create_link_redo_func (NemoFileUndoInfoExt *self,
			   GtkWindow *parent_window)
{
	nemo_file_operations_link (HEAD (self->priv->sources), NULL,
				       self->priv->dest_dir, parent_window,
				       file_undo_info_transfer_callback, self);
}

static void
ext_duplicate_redo_func (NemoFileUndoInfoExt *self,
			 GtkWindow *parent_window)
{
	nemo_file_operations_duplicate (HEAD (self->priv->sources), NULL, parent_window,
					    file_undo_info_transfer_callback, self);
}

static void
ext_copy_redo_func (NemoFileUndoInfoExt *self,
		    GtkWindow *parent_window)
{
	nemo_file_operations_copy (HEAD (self->priv->sources), NULL,
				       self->priv->dest_dir, parent_window,
				       file_undo_info_transfer_callback, self);
}

static void
ext_move_restore_redo_func (NemoFileUndoInfoExt *self,
			    GtkWindow *parent_window)
{
	nemo_file_operations_move (HEAD (self->priv->sources), NULL,
				       self->priv->dest_dir, parent_window,
				       file_undo_info_transfer_callback, self);
}

static void
ext_redo_func (NemoFileUndoInfo *info,
	       GtkWindow *parent_window)
{
	NemoFileUndoInfoExt *self = NEMO_FILE_UNDO_INFO_EXT (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);

	if (op_type == NEMO_FILE_UNDO_OP_MOVE ||
	    op_type == NEMO_FILE_UNDO_OP_RESTORE_FROM_TRASH)  {
		ext_move_restore_redo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_COPY) {
		ext_copy_redo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_DUPLICATE) {
		ext_duplicate_redo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_LINK) {
		ext_create_link_redo_func (self, parent_window);
	} else {
		g_assert_not_reached ();
	}
}

/* The copies may have been changed since, so don't delete them for good */
static void
ext_trash_undo_func (NemoFileUndoInfoExt *self,
		       GtkWindow *parent_window)
{
	nemo_file_operations_trash_or_delete (HEAD (self->priv->destinations), parent_window,
						  file_undo_info_delete_callback, self);
}


static void
ext_move_undo_func (NemoFileUndoInfoExt *self,
		    GtkWindow *parent_window)
{
	nemo_file_operations_move_to_targets (HEAD (self->priv->destinations),
					      HEAD (self->priv->origins),
					      HEAD (self->priv->merged_dirs),
					      parent_window,
					      file_undo_info_transfer_callback, self);
}

static void
ext_create_link_undo_func (NemoFileUndoInfoExt *self,
			   GtkWindow *parent_window)
{
	nemo_file_operations_delete (HEAD (self->priv->destinations), parent_window,
					 file_undo_info_delete_callback, self);
}

static void
ext_undo_func (NemoFileUndoInfo *info,
	       GtkWindow *parent_window)
{
	NemoFileUndoInfoExt *self = NEMO_FILE_UNDO_INFO_EXT (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);

	if (op_type == NEMO_FILE_UNDO_OP_CREATE_LINK) {
		ext_create_link_undo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_MOVE) {
		ext_move_undo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_COPY ||
		   op_type == NEMO_FILE_UNDO_OP_DUPLICATE ||
		   op_type == NEMO_FILE_UNDO_OP_RESTORE_FROM_TRASH) {
		ext_trash_undo_func (self, parent_window);
	} else {
		g_assert_not_reached ();
	}
}

static void
nemo_file_undo_info_ext_init (NemoFileUndoInfoExt *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_ext_get_type (),
						  NemoFileUndoInfoExtDetails);
}

static void
nemo_file_undo_info_ext_finalize (GObject *obj)
{
	NemoFileUndoInfoExt *self = NEMO_FILE_UNDO_INFO_EXT (obj);

	if (self->priv->sources) {
		g_queue_free_full (self->priv->sources, g_object_unref);
	}

	if (self->priv->origins) {
		g_queue_free_full (self->priv->origins, g_object_unref);
	}

	if (self->priv->destinations) {
		g_queue_free_full (self->priv->destinations, g_object_unref);
	}

	if (self->priv->merged_dirs) {
		g_queue_free_full (self->priv->merged_dirs, nemo_file_operations_dir_free);
	}

	g_clear_object (&self->priv->src_dir);
	g_clear_object (&self->priv->dest_dir);

	G_OBJECT_CLASS (nemo_file_undo_info_ext_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_ext_class_init (NemoFileUndoInfoExtClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_ext_finalize;

	iclass->undo_func = ext_undo_func;
	iclass->redo_func = ext_redo_func;
	iclass->strings_func = ext_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoExtDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_ext_new (NemoFileUndoOp op_type,
				 gint item_count,
				 GFile *src_dir,
				 GFile *target_dir)
{
	NemoFileUndoInfoExt *retval;

	retval = g_object_new (NEMO_TYPE_FILE_UNDO_INFO_EXT,
			       "op-type", op_type,
			       "item-count", item_count,
			       NULL);

	retval->priv->src_dir = g_object_ref (src_dir);
	retval->priv->dest_dir = g_object_ref (target_dir);
    retval->priv->destinations = g_queue_new ();
    retval->priv->sources = g_queue_new ();
    retval->priv->origins = g_queue_new ();
    retval->priv->merged_dirs = g_queue_new ();

	return NEMO_FILE_UNDO_INFO (retval);
}

void
nemo_file_undo_info_ext_add_origin_target_pair (NemoFileUndoInfoExt *self,
						    GFile                   *source,
						    GFile                   *origin,
						    GFile                   *target)
{
    if (g_queue_peek_tail (self->priv->sources) != source) {
        g_queue_push_tail (self->priv->sources, g_object_ref (source));
    }
    g_queue_push_tail (self->priv->origins, g_object_ref (origin));
    g_queue_push_tail (self->priv->destinations, g_object_ref (target));
}

void
nemo_file_undo_info_ext_add_merged_dir (NemoFileUndoInfoExt *self,
					GFile               *dir,
					guint32              mode)
{
	NemoFileOperationsDir *merged;

	merged = g_new0 (NemoFileOperationsDir, 1);
	merged->location = g_object_ref (dir);
	merged->mode = mode;
	g_queue_push_tail (self->priv->merged_dirs, merged);
}

/* create new file/folder */
G_DEFINE_TYPE (NemoFileUndoInfoCreate, nemo_file_undo_info_create, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoCreateDetails {
	char *template;
	GFile *target_file;
	gint length;
};

static void
create_strings_func (NemoFileUndoInfo *info,
		     gchar **undo_label,
		     gchar **undo_description,
		     gchar **redo_label,
		     gchar **redo_description)

{
	NemoFileUndoInfoCreate *self = NEMO_FILE_UNDO_INFO_CREATE (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);
	char *name;

	name = g_file_get_parse_name (self->priv->target_file);
	*undo_description = g_strdup_printf (_("Delete '%s'"), name);

	if (op_type == NEMO_FILE_UNDO_OP_CREATE_EMPTY_FILE) {
		*redo_description = g_strdup_printf (_("Create an empty file '%s'"), name);

		*undo_label = g_strdup (_("_Undo Create Empty File"));
		*redo_label = g_strdup (_("_Redo Create Empty File"));
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_FOLDER) {
		*redo_description = g_strdup_printf (_("Create a new folder '%s'"), name);

		*undo_label = g_strdup (_("_Undo Create Folder"));
		*redo_label = g_strdup (_("_Redo Create Folder"));
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_FILE_FROM_TEMPLATE) {
		*redo_description = g_strdup_printf (_("Create new file '%s' from template "), name);

		*undo_label = g_strdup (_("_Undo Create from Template"));
		*redo_label = g_strdup (_("_Redo Create from Template"));
	} else {
		g_assert_not_reached ();
	}

	g_free (name);
}

static void
create_callback (GFile * new_file,
		 gboolean success,
		 gpointer callback_data)
{
	file_undo_info_transfer_callback (NULL, success, callback_data);
}

static void
create_from_template_redo_func (NemoFileUndoInfoCreate *self,
				GtkWindow *parent_window)
{
	GFile *parent;
	gchar *parent_uri, *new_name;

	parent = g_file_get_parent (self->priv->target_file);
	parent_uri = g_file_get_uri (parent);
	new_name = g_file_get_basename (self->priv->target_file);
	nemo_file_operations_new_file_from_template (NULL, NULL,
							 parent_uri, new_name,
							 self->priv->template,
							 create_callback, self);

	g_free (parent_uri);
	g_free (new_name);
	g_object_unref (parent);
}

static void
create_folder_redo_func (NemoFileUndoInfoCreate *self,
			 GtkWindow *parent_window)
{
	GFile *parent;
	gchar *parent_uri;

	parent = g_file_get_parent (self->priv->target_file);
	parent_uri = g_file_get_uri (parent);
	nemo_file_operations_new_folder (NULL, NULL, parent_uri,
					     create_callback, self);

	g_free (parent_uri);
	g_object_unref (parent);
}

static void
create_empty_redo_func (NemoFileUndoInfoCreate *self,
			GtkWindow *parent_window)

{
	GFile *parent;
	gchar *parent_uri;
	gchar *new_name;

	parent = g_file_get_parent (self->priv->target_file);
	parent_uri = g_file_get_uri (parent);
	new_name = g_file_get_basename (self->priv->target_file);
	nemo_file_operations_new_file (NULL, NULL, parent_uri,
					   new_name,
					   self->priv->template,
					   self->priv->length,
					   create_callback, self);

	g_free (parent_uri);
	g_free (new_name);
	g_object_unref (parent);
}

static void
create_redo_func (NemoFileUndoInfo *info,
		  GtkWindow *parent_window)
{
	NemoFileUndoInfoCreate *self = NEMO_FILE_UNDO_INFO_CREATE (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);

	if (op_type == NEMO_FILE_UNDO_OP_CREATE_EMPTY_FILE) {
		create_empty_redo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_FOLDER) {
		create_folder_redo_func (self, parent_window);
	} else if (op_type == NEMO_FILE_UNDO_OP_CREATE_FILE_FROM_TEMPLATE) {
		create_from_template_redo_func (self, parent_window);
	} else {
		g_assert_not_reached ();
	}
}

static void
create_undo_func (NemoFileUndoInfo *info,
		  GtkWindow *parent_window)
{
	NemoFileUndoInfoCreate *self = NEMO_FILE_UNDO_INFO_CREATE (info);
	GList *files = NULL;

	files = g_list_append (files, g_object_ref (self->priv->target_file));
	nemo_file_operations_delete (files, parent_window,
					 file_undo_info_delete_callback, self);

	g_list_free_full (files, g_object_unref);
}

static void
nemo_file_undo_info_create_init (NemoFileUndoInfoCreate *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_create_get_type (),
						  NemoFileUndoInfoCreateDetails);
}

static void
nemo_file_undo_info_create_finalize (GObject *obj)
{
	NemoFileUndoInfoCreate *self = NEMO_FILE_UNDO_INFO_CREATE (obj);
	g_clear_object (&self->priv->target_file);
	g_free (self->priv->template);	

	G_OBJECT_CLASS (nemo_file_undo_info_create_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_create_class_init (NemoFileUndoInfoCreateClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_create_finalize;

	iclass->undo_func = create_undo_func;
	iclass->redo_func = create_redo_func;
	iclass->strings_func = create_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoCreateDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_create_new (NemoFileUndoOp op_type)
{
	return g_object_new (NEMO_TYPE_FILE_UNDO_INFO_CREATE,
			     "op-type", op_type,
			     "item-count", 1,
			     NULL);
}

void
nemo_file_undo_info_create_set_data (NemoFileUndoInfoCreate *self,
                                         GFile                      *file,
                                         const char                 *template,
					 gint                        length)
{
	self->priv->target_file = g_object_ref (file);
	/* The contents of a new file, not terminated, or the URI of a template */
	self->priv->template = length > 0 ? g_memdup (template, length) : g_strdup (template);
	self->priv->length = length;
}

/* rename */
G_DEFINE_TYPE (NemoFileUndoInfoRename, nemo_file_undo_info_rename, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoRenameDetails {
	GFile *old_file;
	GFile *new_file;
	gchar *old_display_name;
	gchar *new_display_name;
};

static void
rename_strings_func (NemoFileUndoInfo *info,
		     gchar **undo_label,
		     gchar **undo_description,
		     gchar **redo_label,
		     gchar **redo_description)
{
	NemoFileUndoInfoRename *self = NEMO_FILE_UNDO_INFO_RENAME (info);
	gchar *new_name, *old_name;

	new_name = g_file_get_parse_name (self->priv->new_file);
	old_name = g_file_get_parse_name (self->priv->old_file);

	*undo_description = g_strdup_printf (_("Rename '%s' as '%s'"), new_name, old_name);
	*redo_description = g_strdup_printf (_("Rename '%s' as '%s'"), old_name, new_name);

	*undo_label = g_strdup (_("_Undo Rename"));
	*redo_label = g_strdup (_("_Redo Rename"));

	g_free (old_name);
	g_free (new_name);
}

static void
rename_redo_func (NemoFileUndoInfo *info,
		  GtkWindow *parent_window)
{
	NemoFileUndoInfoRename *self = NEMO_FILE_UNDO_INFO_RENAME (info);
	NemoFile *file;

	file = nemo_file_get (self->priv->old_file);
	nemo_file_rename (file, self->priv->new_display_name,
			      file_undo_info_operation_callback, self);

	nemo_file_unref (file);
}

static void
rename_undo_func (NemoFileUndoInfo *info,
		  GtkWindow *parent_window)
{
	NemoFileUndoInfoRename *self = NEMO_FILE_UNDO_INFO_RENAME (info);
	NemoFile *file;

	file = nemo_file_get (self->priv->new_file);
	nemo_file_rename (file, self->priv->old_display_name,
			      file_undo_info_operation_callback, self);

	nemo_file_unref (file);
}

static void
nemo_file_undo_info_rename_init (NemoFileUndoInfoRename *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_rename_get_type (),
						  NemoFileUndoInfoRenameDetails);
}

static void
nemo_file_undo_info_rename_finalize (GObject *obj)
{
	NemoFileUndoInfoRename *self = NEMO_FILE_UNDO_INFO_RENAME (obj);
	g_clear_object (&self->priv->old_file);
	g_clear_object (&self->priv->new_file);
	g_free (self->priv->old_display_name);
	g_free (self->priv->new_display_name);

	G_OBJECT_CLASS (nemo_file_undo_info_rename_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_rename_class_init (NemoFileUndoInfoRenameClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_rename_finalize;

	iclass->undo_func = rename_undo_func;
	iclass->redo_func = rename_redo_func;
	iclass->strings_func = rename_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoRenameDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_rename_new (void)
{
	return g_object_new (NEMO_TYPE_FILE_UNDO_INFO_RENAME,
			     "op-type", NEMO_FILE_UNDO_OP_RENAME,
			     "item-count", 1,
			     NULL);
}

void
nemo_file_undo_info_rename_set_data_pre (NemoFileUndoInfoRename *self,
					     GFile                      *old_file,
					     gchar                      *old_display_name,
					     gchar                      *new_display_name)
{
	self->priv->old_file = g_object_ref (old_file);
	self->priv->old_display_name = g_strdup (old_display_name);
	self->priv->new_display_name = g_strdup (new_display_name);
}

void
nemo_file_undo_info_rename_set_data_post (NemoFileUndoInfoRename *self,
					      GFile                      *new_file)
{
	self->priv->new_file = g_object_ref (new_file);
}

/* trash */
G_DEFINE_TYPE (NemoFileUndoInfoTrash, nemo_file_undo_info_trash, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoTrashDetails {
	GHashTable *trashed;
};

static void
trash_strings_func (NemoFileUndoInfo *info,
		    gchar **undo_label,
		    gchar **undo_description,
		    gchar **redo_label,
		    gchar **redo_description)
{
	NemoFileUndoInfoTrash *self = NEMO_FILE_UNDO_INFO_TRASH (info);
	gint count = g_hash_table_size (self->priv->trashed);

	if (count != 1) {
		*undo_description = g_strdup_printf (ngettext ("Restore %d item from trash",
							       "Restore %d items from trash", count),
						     count);
		*redo_description = g_strdup_printf (ngettext ("Move %d item to trash",
							       "Move %d items to trash", count),
						     count);
	} else {
		GList *keys;
		char *name, *orig_path;
		GFile *file;

		keys = g_hash_table_get_keys (self->priv->trashed);
		file = keys->data;
		name = g_file_get_basename (file);
		orig_path = g_file_get_path (file);
		*undo_description = g_strdup_printf (_("Restore '%s' to '%s'"), name, orig_path);

		g_free (name);
		g_free (orig_path);
		g_list_free (keys);

		name = g_file_get_parse_name (file);
		*redo_description = g_strdup_printf (_("Move '%s' to trash"), name);

		g_free (name);
	}

	*undo_label = g_strdup (_("_Undo Trash"));
	*redo_label = g_strdup (_("_Redo Trash"));
}

static void
trash_redo_func (NemoFileUndoInfo *info,
		 GtkWindow *parent_window)
{
	NemoFileUndoInfoTrash *self = NEMO_FILE_UNDO_INFO_TRASH (info);

	if (g_hash_table_size (self->priv->trashed) > 0) {
		GList *locations;

		locations = g_hash_table_get_keys (self->priv->trashed);
		nemo_file_operations_trash_or_delete (locations, parent_window,
							  file_undo_info_delete_callback, self);

		g_list_free (locations);
	}
}

/* Work done in a thread doesn't have a progress info to keep us running */
static void
hold_application (void)
{
	if (g_application_get_default () != NULL) {
		g_application_hold (g_application_get_default ());
	}
}

static void
release_application (void)
{
	if (g_application_get_default () != NULL) {
		g_application_release (g_application_get_default ());
	}
}

#define MAX_TRASH_ERRORS 5

typedef struct {
	GtkWindow *parent_window;
	GHashTable *restored;	/* like priv->trashed */
	GString *errors;
	guint n_errors;
	gboolean retry;
} TrashRestore;

static void
trash_restore_free (gpointer data)
{
	TrashRestore *restore = data;

	g_clear_weak_pointer (&restore->parent_window);
	g_hash_table_unref (restore->restored);
	g_string_free (restore->errors, TRUE);
	g_free (restore);
}

static void
trash_restore_add_error (TrashRestore *restore,
			 GFile *file,
			 const char *message)
{
	char *name;

	if (++restore->n_errors <= MAX_TRASH_ERRORS) {
		name = g_file_get_parse_name (file);
		if (restore->errors->len > 0) {
			g_string_append_c (restore->errors, '\n');
		}
		g_string_append (restore->errors, name);
		if (message != NULL) {
			g_string_append_printf (restore->errors, ": %s", message);
		}
		g_free (name);
	} else if (restore->n_errors == MAX_TRASH_ERRORS + 1) {
		g_string_append (restore->errors, "\n\xE2\x80\xA6");
	}
}

static void
trash_restore_thread (GTask *task,
		      gpointer source_object,
		      gpointer task_data,
		      GCancellable *cancellable)
{
	NemoFileUndoInfoTrash *self = NEMO_FILE_UNDO_INFO_TRASH (source_object);
	TrashRestore *restore = task_data;
	GFileEnumerator *enumerator;
	GHashTable *to_restore;
	GHashTableIter iter;
	gpointer key, value;
	GFile *trash;
	GError *error = NULL;

	to_restore = g_hash_table_new_full (g_file_hash, (GEqualFunc) g_file_equal, 
					    g_object_unref, g_object_unref);

	trash = g_file_new_for_uri ("trash:///");

	enumerator = g_file_enumerate_children (trash,
			G_FILE_ATTRIBUTE_STANDARD_NAME","
			G_FILE_ATTRIBUTE_TRASH_DELETION_DATE","
			G_FILE_ATTRIBUTE_TRASH_ORIG_PATH,
			G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
			NULL, &error);

	if (enumerator) {
		GFileInfo *info;
		gpointer lookupvalue;
		GTimeVal timeval;
		glong trash_time, orig_trash_time;
		const char *origpath;
		GFile *origfile;
		const char *time_string;

		while ((info = g_file_enumerator_next_file (enumerator, NULL, &error)) != NULL) {
			/* Retrieve the original file uri */
			origpath = g_file_info_get_attribute_byte_string (info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
			if (origpath == NULL) {
				g_object_unref (info);
				continue;
			}
			origfile = g_file_new_for_path (origpath);

			lookupvalue = g_hash_table_lookup (self->priv->trashed, origfile);

			if (lookupvalue) {
				orig_trash_time = GPOINTER_TO_SIZE (lookupvalue);
				time_string = g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE);
				if (time_string != NULL) {
					g_time_val_from_iso8601 (time_string, &timeval);
					trash_time = timeval.tv_sec;
				} else {
					trash_time = 0;
				}

				if (ABS (orig_trash_time - trash_time) <= TRASH_TIME_EPSILON) {
					/* File in the trash */
					g_hash_table_insert (to_restore, g_object_ref (origfile),
							     g_file_get_child (trash, g_file_info_get_name (info)));
				}
			}

			g_object_unref (origfile);
			g_object_unref (info);
		}
		g_file_enumerator_close (enumerator, FALSE, NULL);
		g_object_unref (enumerator);
	}
	g_object_unref (trash);

	g_hash_table_iter_init (&iter, self->priv->trashed);
	while (g_hash_table_iter_next (&iter, &key, &value)) {
		GFile *origfile = key;
		GFile *item = g_hash_table_lookup (to_restore, origfile);

		if (item == NULL) {
			/* Not in the trash any more, or we couldn't look */
			trash_restore_add_error (restore, origfile, error != NULL ? error->message : NULL);
		} else {
			GError *move_error = NULL;

			if (g_file_move (item, origfile, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &move_error)) {
				g_hash_table_insert (restore->restored, g_object_ref (origfile), value);
				nemo_file_changes_queue_file_added (origfile);
			} else {
				trash_restore_add_error (restore, origfile, move_error->message);
				restore->retry = TRUE;
				g_error_free (move_error);
			}
		}
	}

	g_hash_table_destroy (to_restore);
	g_clear_error (&error);

	g_task_return_boolean (task, TRUE);
}

static void
trash_restore_ready (GObject *source,
		     GAsyncResult *res,
		     gpointer user_data)
{
	NemoFileUndoInfoTrash *self = NEMO_FILE_UNDO_INFO_TRASH (source);
	TrashRestore *restore = g_task_get_task_data (G_TASK (res));
	gboolean success;

	nemo_file_changes_consume_changes (TRUE);

	success = g_hash_table_size (restore->restored) > 0;
	if (success) {
		/* Redo must not trash what is now in the place of the others */
		g_hash_table_unref (self->priv->trashed);
		self->priv->trashed = g_hash_table_ref (restore->restored);
	}

	/* If nothing was restored because there are new files with the same
	 * names, allow another try after those are renamed. */
	file_undo_info_complete_apply (NEMO_FILE_UNDO_INFO (self), success, restore->retry);

	if (restore->n_errors > 0) {
		eel_show_error_dialog (_("The item cannot be restored from trash"),
				       restore->errors->str,
				       restore->parent_window);
	}

	release_application ();
}

static void
trash_undo_func (NemoFileUndoInfo *info,
		 GtkWindow *parent_window)
{
	TrashRestore *restore;
	GTask *task;

	restore = g_new0 (TrashRestore, 1);
	g_set_weak_pointer (&restore->parent_window, parent_window);
	restore->restored = g_hash_table_new_full (g_file_hash, (GEqualFunc) g_file_equal,
						   g_object_unref, NULL);
	restore->errors = g_string_new (NULL);

	hold_application ();

	task = g_task_new (info, NULL, trash_restore_ready, NULL);
	g_task_set_task_data (task, restore, trash_restore_free);
	g_task_run_in_thread (task, trash_restore_thread);
	g_object_unref (task);
}

static void
nemo_file_undo_info_trash_init (NemoFileUndoInfoTrash *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_trash_get_type (),
						  NemoFileUndoInfoTrashDetails);
	self->priv->trashed =
		g_hash_table_new_full (g_file_hash, (GEqualFunc) g_file_equal, 
				       g_object_unref, NULL);
}

static void
nemo_file_undo_info_trash_finalize (GObject *obj)
{
	NemoFileUndoInfoTrash *self = NEMO_FILE_UNDO_INFO_TRASH (obj);
	g_hash_table_destroy (self->priv->trashed);

	G_OBJECT_CLASS (nemo_file_undo_info_trash_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_trash_class_init (NemoFileUndoInfoTrashClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_trash_finalize;

	iclass->undo_func = trash_undo_func;
	iclass->redo_func = trash_redo_func;
	iclass->strings_func = trash_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoTrashDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_trash_new (gint item_count)
{
	return g_object_new (NEMO_TYPE_FILE_UNDO_INFO_TRASH,
			     "op-type", NEMO_FILE_UNDO_OP_MOVE_TO_TRASH,
			     "item-count", item_count,
			     NULL);
}

void
nemo_file_undo_info_trash_add_file (NemoFileUndoInfoTrash *self,
					GFile                     *file)
{
	GTimeVal current_time;
	gsize orig_trash_time;

	g_get_current_time (&current_time);
	orig_trash_time = current_time.tv_sec;

	g_hash_table_insert (self->priv->trashed, g_object_ref (file), GSIZE_TO_POINTER (orig_trash_time));
}

/* recursive permissions */
G_DEFINE_TYPE (NemoFileUndoInfoRecPermissions, nemo_file_undo_info_rec_permissions, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoRecPermissionsDetails {
	GFile *dest_dir;
	GHashTable *original_permissions;
	guint32 dir_mask;
	guint32 dir_permissions;
	guint32 file_mask;
	guint32 file_permissions;
};

static void
rec_permissions_strings_func (NemoFileUndoInfo *info,
			      gchar **undo_label,
			      gchar **undo_description,
			      gchar **redo_label,
			      gchar **redo_description)
{
	NemoFileUndoInfoRecPermissions *self = NEMO_FILE_UNDO_INFO_REC_PERMISSIONS (info);
	char *name;

	name = g_file_get_path (self->priv->dest_dir);

	*undo_description = g_strdup_printf (_("Restore original permissions of items enclosed in '%s'"), name);
	*redo_description = g_strdup_printf (_("Set permissions of items enclosed in '%s'"), name);

	*undo_label = g_strdup (_("_Undo Change Permissions"));
	*redo_label = g_strdup (_("_Redo Change Permissions"));

	g_free (name);
}

static void
rec_permissions_callback (gboolean success,
			  gpointer callback_data)
{
	file_undo_info_transfer_callback (NULL, success, callback_data);
}

static void
rec_permissions_redo_func (NemoFileUndoInfo *info,
			   GtkWindow *parent_window)
{
	NemoFileUndoInfoRecPermissions *self = NEMO_FILE_UNDO_INFO_REC_PERMISSIONS (info);
	gchar *parent_uri;

	parent_uri = g_file_get_uri (self->priv->dest_dir);
	nemo_file_set_permissions_recursive (parent_uri,
						 self->priv->file_permissions,
						 self->priv->file_mask,
						 self->priv->dir_permissions,
						 self->priv->dir_mask,
						 rec_permissions_callback, self);
	g_free (parent_uri);
}

static void
restore_permissions (const char *uri,
		     guint32 permissions)
{
	GFile *file;

	file = g_file_new_for_uri (uri);
	g_file_set_attribute_uint32 (file,
				     G_FILE_ATTRIBUTE_UNIX_MODE,
				     permissions, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
	g_object_unref (file);
}

static void
rec_permissions_undo_thread (GTask *task,
			     gpointer source_object,
			     gpointer task_data,
			     GCancellable *cancellable)
{
	NemoFileUndoInfoRecPermissions *self = NEMO_FILE_UNDO_INFO_REC_PERMISSIONS (source_object);
	GList *uris, *l;
	guint32 perm;

	/* Sorted, so that a folder comes before its contents. It must be
	 * accessible while we work on those, even if it wasn't before. */
	uris = g_list_sort (g_hash_table_get_keys (self->priv->original_permissions), (GCompareFunc) strcmp);
	for (l = uris; l != NULL; l = l->next) {
		perm = GPOINTER_TO_UINT (g_hash_table_lookup (self->priv->original_permissions, l->data));
		restore_permissions (l->data, S_ISDIR (perm) ? perm | S_IRWXU : perm);
	}
	for (l = g_list_last (uris); l != NULL; l = l->prev) {
		perm = GPOINTER_TO_UINT (g_hash_table_lookup (self->priv->original_permissions, l->data));
		if (S_ISDIR (perm) && (perm & S_IRWXU) != S_IRWXU) {
			restore_permissions (l->data, perm);
		}
	}
	g_list_free (uris);

	g_task_return_boolean (task, TRUE);
}

static void
rec_permissions_undo_ready (GObject *source,
			    GAsyncResult *res,
			    gpointer user_data)
{
	file_undo_info_transfer_callback (NULL, TRUE, source);
	release_application ();
}

static void
rec_permissions_undo_func (NemoFileUndoInfo *info,
			   GtkWindow *parent_window)
{
	GTask *task;

	hold_application ();

	task = g_task_new (info, NULL, rec_permissions_undo_ready, NULL);
	g_task_run_in_thread (task, rec_permissions_undo_thread);
	g_object_unref (task);
}

static void
nemo_file_undo_info_rec_permissions_init (NemoFileUndoInfoRecPermissions *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_rec_permissions_get_type (),
						  NemoFileUndoInfoRecPermissionsDetails);

	self->priv->original_permissions =
		g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}

static void
nemo_file_undo_info_rec_permissions_finalize (GObject *obj)
{
	NemoFileUndoInfoRecPermissions *self = NEMO_FILE_UNDO_INFO_REC_PERMISSIONS (obj);

	g_hash_table_destroy (self->priv->original_permissions);
	g_clear_object (&self->priv->dest_dir);

	G_OBJECT_CLASS (nemo_file_undo_info_rec_permissions_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_rec_permissions_class_init (NemoFileUndoInfoRecPermissionsClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_rec_permissions_finalize;

	iclass->undo_func = rec_permissions_undo_func;
	iclass->redo_func = rec_permissions_redo_func;
	iclass->strings_func = rec_permissions_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoRecPermissionsDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_rec_permissions_new (GFile   *dest,
					     guint32 file_permissions,
					     guint32 file_mask,
					     guint32 dir_permissions,
					     guint32 dir_mask)
{
	NemoFileUndoInfoRecPermissions *retval;

	retval = g_object_new (NEMO_TYPE_FILE_UNDO_INFO_REC_PERMISSIONS,
			       "op-type", NEMO_FILE_UNDO_OP_RECURSIVE_SET_PERMISSIONS,
			       "item-count", 1,
			       NULL);

	retval->priv->dest_dir = g_object_ref (dest);
	retval->priv->file_permissions = file_permissions;
	retval->priv->file_mask = file_mask;
	retval->priv->dir_permissions = dir_permissions;
	retval->priv->dir_mask = dir_mask;

	return NEMO_FILE_UNDO_INFO (retval);
}

void
nemo_file_undo_info_rec_permissions_add_file (NemoFileUndoInfoRecPermissions *self,
						  GFile                              *file,
						  guint32                             permission)
{
	gchar *original_uri = g_file_get_uri (file);
	g_hash_table_insert (self->priv->original_permissions, original_uri, GUINT_TO_POINTER (permission));
}

/* single file change permissions */
G_DEFINE_TYPE (NemoFileUndoInfoPermissions, nemo_file_undo_info_permissions, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoPermissionsDetails {
	GFile *target_file;
	guint32 current_permissions;
	guint32 new_permissions;
};

static void
permissions_strings_func (NemoFileUndoInfo *info,
			  gchar **undo_label,
			  gchar **undo_description,
			  gchar **redo_label,
			  gchar **redo_description)
{
	NemoFileUndoInfoPermissions *self = NEMO_FILE_UNDO_INFO_PERMISSIONS (info);
	gchar *name;

	name = g_file_get_parse_name (self->priv->target_file);
	*undo_description = g_strdup_printf (_("Restore original permissions of '%s'"), name);
	*redo_description = g_strdup_printf (_("Set permissions of '%s'"), name);

	*undo_label = g_strdup (_("_Undo Change Permissions"));
	*redo_label = g_strdup (_("_Redo Change Permissions"));

	g_free (name);
}

static void
permissions_real_func (NemoFileUndoInfoPermissions *self,
		       guint32 permissions)
{
	NemoFile *file;

	file = nemo_file_get (self->priv->target_file);
	nemo_file_set_permissions (file, permissions,
				       file_undo_info_operation_callback, self);

	nemo_file_unref (file);
}

static void
permissions_redo_func (NemoFileUndoInfo *info, 
		       GtkWindow *parent_window)
{
	NemoFileUndoInfoPermissions *self = NEMO_FILE_UNDO_INFO_PERMISSIONS (info);
	permissions_real_func (self, self->priv->new_permissions);
}

static void
permissions_undo_func (NemoFileUndoInfo *info, 
		       GtkWindow *parent_window)
{
	NemoFileUndoInfoPermissions *self = NEMO_FILE_UNDO_INFO_PERMISSIONS (info);
	permissions_real_func (self, self->priv->current_permissions);
}

static void
nemo_file_undo_info_permissions_init (NemoFileUndoInfoPermissions *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_permissions_get_type (),
						  NemoFileUndoInfoPermissionsDetails);
}

static void
nemo_file_undo_info_permissions_finalize (GObject *obj)
{
	NemoFileUndoInfoPermissions *self = NEMO_FILE_UNDO_INFO_PERMISSIONS (obj);
	g_clear_object (&self->priv->target_file);

	G_OBJECT_CLASS (nemo_file_undo_info_permissions_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_permissions_class_init (NemoFileUndoInfoPermissionsClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_permissions_finalize;

	iclass->undo_func = permissions_undo_func;
	iclass->redo_func = permissions_redo_func;
	iclass->strings_func = permissions_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoPermissionsDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_permissions_new (GFile   *file,
					 guint32  current_permissions,
					 guint32  new_permissions)
{
	NemoFileUndoInfoPermissions *retval;

	retval = g_object_new (NEMO_TYPE_FILE_UNDO_INFO_PERMISSIONS,
			     "op-type", NEMO_FILE_UNDO_OP_SET_PERMISSIONS,
			     "item-count", 1,
			     NULL);

	retval->priv->target_file = g_object_ref (file);
	retval->priv->current_permissions = current_permissions;
	retval->priv->new_permissions = new_permissions;

	return NEMO_FILE_UNDO_INFO (retval);
}

/* group and owner change */
G_DEFINE_TYPE (NemoFileUndoInfoOwnership, nemo_file_undo_info_ownership, NEMO_TYPE_FILE_UNDO_INFO)

struct _NemoFileUndoInfoOwnershipDetails {
	GFile *target_file;
	char *original_ownership;
	char *new_ownership;
};

static void
ownership_strings_func (NemoFileUndoInfo *info,
			gchar **undo_label,
			gchar **undo_description,
			gchar **redo_label,
			gchar **redo_description)
{
	NemoFileUndoInfoOwnership *self = NEMO_FILE_UNDO_INFO_OWNERSHIP (info);
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (info);
	gchar *name;

	name = g_file_get_parse_name (self->priv->target_file);

	if (op_type == NEMO_FILE_UNDO_OP_CHANGE_GROUP) {
		*undo_description = g_strdup_printf (_("Restore group of '%s' to '%s'"),
						     name, self->priv->original_ownership);
		*redo_description = g_strdup_printf (_("Set group of '%s' to '%s'"),
						     name, self->priv->new_ownership);

		*undo_label = g_strdup (_("_Undo Change Group"));
		*redo_label = g_strdup (_("_Redo Change Group"));
	} else if (op_type == NEMO_FILE_UNDO_OP_CHANGE_OWNER) {
		*undo_description = g_strdup_printf (_("Restore owner of '%s' to '%s'"),
						     name, self->priv->original_ownership);
		*redo_description = g_strdup_printf (_("Set owner of '%s' to '%s'"),
						     name, self->priv->new_ownership);

		*undo_label = g_strdup (_("_Undo Change Owner"));
		*redo_label = g_strdup (_("_Redo Change Owner"));
	}

	g_free (name);
}

static void
ownership_real_func (NemoFileUndoInfoOwnership *self,
		     const gchar *ownership)
{
	NemoFileUndoOp op_type = nemo_file_undo_info_get_op_type (NEMO_FILE_UNDO_INFO (self));
	NemoFile *file;

	file = nemo_file_get (self->priv->target_file);

	if (op_type == NEMO_FILE_UNDO_OP_CHANGE_OWNER) {
		nemo_file_set_owner (file,
					 ownership,
					 file_undo_info_operation_callback, self);
	} else if (op_type == NEMO_FILE_UNDO_OP_CHANGE_GROUP) {
		nemo_file_set_group (file,
					 ownership,
					 file_undo_info_operation_callback, self);
	}

	nemo_file_unref (file);
}

static void
ownership_redo_func (NemoFileUndoInfo *info,
		     GtkWindow *parent_window)
{
	NemoFileUndoInfoOwnership *self = NEMO_FILE_UNDO_INFO_OWNERSHIP (info);
	ownership_real_func (self, self->priv->new_ownership);
}

static void
ownership_undo_func (NemoFileUndoInfo *info,
		     GtkWindow *parent_window)
{
	NemoFileUndoInfoOwnership *self = NEMO_FILE_UNDO_INFO_OWNERSHIP (info);
	ownership_real_func (self, self->priv->original_ownership);
}

static void
nemo_file_undo_info_ownership_init (NemoFileUndoInfoOwnership *self)
{
	self->priv = G_TYPE_INSTANCE_GET_PRIVATE (self, nemo_file_undo_info_ownership_get_type (),
						  NemoFileUndoInfoOwnershipDetails);
}

static void
nemo_file_undo_info_ownership_finalize (GObject *obj)
{
	NemoFileUndoInfoOwnership *self = NEMO_FILE_UNDO_INFO_OWNERSHIP (obj);

	g_clear_object (&self->priv->target_file);
	g_free (self->priv->original_ownership);
	g_free (self->priv->new_ownership);

	G_OBJECT_CLASS (nemo_file_undo_info_ownership_parent_class)->finalize (obj);
}

static void
nemo_file_undo_info_ownership_class_init (NemoFileUndoInfoOwnershipClass *klass)
{
	GObjectClass *oclass = G_OBJECT_CLASS (klass);
	NemoFileUndoInfoClass *iclass = NEMO_FILE_UNDO_INFO_CLASS (klass);

	oclass->finalize = nemo_file_undo_info_ownership_finalize;

	iclass->undo_func = ownership_undo_func;
	iclass->redo_func = ownership_redo_func;
	iclass->strings_func = ownership_strings_func;

	g_type_class_add_private (klass, sizeof (NemoFileUndoInfoOwnershipDetails));
}

NemoFileUndoInfo *
nemo_file_undo_info_ownership_new (NemoFileUndoOp  op_type,
				       GFile              *file,
				       const char         *current_data,
				       const char         *new_data)
{
	NemoFileUndoInfoOwnership *retval;

	retval = g_object_new (NEMO_TYPE_FILE_UNDO_INFO_OWNERSHIP,
			       "item-count", 1,
			       "op-type", op_type,
			       NULL);

	retval->priv->target_file = g_object_ref (file);
	retval->priv->original_ownership = g_strdup (current_data);
	retval->priv->new_ownership = g_strdup (new_data);

	return NEMO_FILE_UNDO_INFO (retval);
}

gboolean
nemo_file_undo_info_is_empty (NemoFileUndoInfo *self)
{
	if (NEMO_IS_FILE_UNDO_INFO_EXT (self)) {
		return g_queue_is_empty (NEMO_FILE_UNDO_INFO_EXT (self)->priv->destinations);
	} else if (NEMO_IS_FILE_UNDO_INFO_CREATE (self)) {
		return NEMO_FILE_UNDO_INFO_CREATE (self)->priv->target_file == NULL;
	} else if (NEMO_IS_FILE_UNDO_INFO_RENAME (self)) {
		return NEMO_FILE_UNDO_INFO_RENAME (self)->priv->new_file == NULL;
	} else if (NEMO_IS_FILE_UNDO_INFO_TRASH (self)) {
		return g_hash_table_size (NEMO_FILE_UNDO_INFO_TRASH (self)->priv->trashed) == 0;
	} else if (NEMO_IS_FILE_UNDO_INFO_REC_PERMISSIONS (self)) {
		return g_hash_table_size (NEMO_FILE_UNDO_INFO_REC_PERMISSIONS (self)->priv->original_permissions) == 0;
	}

	return FALSE;
}
