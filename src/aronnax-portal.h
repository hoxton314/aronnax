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
 * ARONNAX_PORTAL_OBJECT_PATH on @connection.
 *
 * xdg-desktop-portal D-Bus-activates us while it starts and waits for our
 * reply to Properties.GetAll before it takes its own bus name. Meanwhile
 * GtkApplication's startup waits for that name: without a GNOME or Xfce
 * session manager it creates a proxy for the portal's Inhibit interface,
 * synchronously and with autostart, whatever GTK_USE_PORTAL and
 * "register-session" say. That is a deadlock until the portal's 25 s timeout,
 * so GetAll is answered outside the main loop. */
AronnaxPortal *aronnax_portal_new (GDBusConnection *connection, GError **error);

/* With GTK_USE_PORTAL=1, GTK reads its settings from xdg-desktop-portal
 * synchronously while opening the display. When the portal is what started
 * us (D-Bus activation of org.Aronnax), it is blocked waiting for us, so that
 * read deadlocks until the portal's 25 s timeout and the portal comes up
 * without a FileChooser for the rest of the session. Hide the variable from
 * GTK's init (call before g_application_run) and put it back once GTK is up
 * (GDK caches its decision), so apps Aronnax launches still inherit it. */
void aronnax_portal_env_hide (void);
void aronnax_portal_env_restore (void);

G_END_DECLS

#endif /* ARONNAX_PORTAL_H */
