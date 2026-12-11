/* aronnax-portal.h - xdg-desktop-portal FileChooser backend
 *
 * Copyright (C) 2026 Aronnax contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef ARONNAX_PORTAL_H
#define ARONNAX_PORTAL_H

#include <gio/gio.h>

G_BEGIN_DECLS

#define ARONNAX_PORTAL_OBJECT_PATH "/org/freedesktop/portal/desktop"

#define ARONNAX_TYPE_PORTAL (aronnax_portal_get_type ())
G_DECLARE_FINAL_TYPE (AronnaxPortal, aronnax_portal, ARONNAX, PORTAL, GObject)

/* Exports org.freedesktop.impl.portal.FileChooser at
 * ARONNAX_PORTAL_OBJECT_PATH on @connection. */
AronnaxPortal *aronnax_portal_new (GDBusConnection *connection, GError **error);

G_END_DECLS

#endif /* ARONNAX_PORTAL_H */
