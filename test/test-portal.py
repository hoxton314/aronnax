#!/usr/bin/env python3
"""Checks the xdg-desktop-portal FileChooser backend of an installed Aronnax.

Usage: dbus-run-session -- test/test-portal.py /path/to/aronnax

Needs a display and a private session bus. Uses throwaway HOME/XDG dirs.
"""
import os
import subprocess
import sys
import tempfile

import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib

NAME = 'org.Aronnax'
PATH = '/org/freedesktop/portal/desktop'
IFACE = 'org.freedesktop.impl.portal.FileChooser'

SUCCESS, CANCELLED, OTHER = 0, 1, 2


def bytestring(path):
    return GLib.Variant('ay', path.encode() + b'\0')


class Request:
    """One FileChooser call; .response stays None while the picker is open."""
    serial = 0

    def __init__(self, bus, method, options):
        Request.serial += 1
        self.bus = bus
        self.handle = '%s/request/test/r%d' % (PATH, Request.serial)
        self.response = None
        self.results = None
        bus.call(NAME, PATH, IFACE, method,
                 GLib.Variant('(osssa{sv})', (self.handle, 'test.app', '', 'Test', options)),
                 None, Gio.DBusCallFlags.NONE, GLib.MAXINT, None, self._done)

    def _done(self, bus, result):
        self.response, self.results = bus.call_finish(result).unpack()

    def close(self):
        def closed(bus, result):
            try:
                bus.call_finish(result)
            except GLib.Error as error:
                # On a busy machine the app may not have got to the request yet.
                if error.matches(Gio.dbus_error_quark(), Gio.DBusError.UNKNOWN_METHOD) or \
                        error.matches(Gio.dbus_error_quark(), Gio.DBusError.UNKNOWN_OBJECT):
                    GLib.timeout_add(500, self.close)
                else:
                    raise

        self.bus.call(NAME, self.handle, 'org.freedesktop.impl.portal.Request', 'Close',
                      None, None, Gio.DBusCallFlags.NONE, -1, None, closed)
        return GLib.SOURCE_REMOVE


def iterate(seconds, until=lambda: False):
    context = GLib.MainContext.default()
    timed_out = []
    GLib.timeout_add(int(seconds * 1000), lambda: timed_out.append(True))
    while not timed_out and not until():
        context.iteration(True)


def expect_open_then_close(bus, what, method, options):
    request = Request(bus, method, options)
    iterate(3, lambda: request.response is not None)
    assert request.response is None, '%s: the picker closed by itself: %s' % (what, request.response)
    request.close()
    iterate(30, lambda: request.response is not None)
    assert request.response == CANCELLED, '%s: Close gave %s' % (what, request.response)
    print('ok:', what)


def main():
    app = sys.argv[1]

    with tempfile.TemporaryDirectory() as home:
        for var, name in (('HOME', ''), ('XDG_CONFIG_HOME', 'config'),
                          ('XDG_DATA_HOME', 'data'), ('XDG_CACHE_HOME', 'cache')):
            os.environ[var] = os.path.join(home, name)
        os.environ['GSETTINGS_BACKEND'] = 'memory'
        os.environ['GVFS_DISABLE_FUSE'] = '1'

        bus = Gio.bus_get_sync(Gio.BusType.SESSION)
        owned = []
        Gio.bus_watch_name_on_connection(bus, NAME, Gio.BusNameWatcherFlags.NONE,
                                         lambda *_: owned.append(True), None)
        # A regular window keeps the process alive between the requests.
        process = subprocess.Popen([app, home])

        try:
            iterate(30, lambda: owned)
            assert owned, 'aronnax did not take ' + NAME
            iterate(2)

            expect_open_then_close(bus, 'existing folder', 'OpenFile',
                                   {'current_folder': bytestring(home)})
            expect_open_then_close(bus, 'folder that is gone', 'OpenFile',
                                   {'current_folder': bytestring(home + '/gone/deeper')})
            expect_open_then_close(bus, 'save, folder that is gone', 'SaveFile',
                                   {'current_folder': bytestring('/no/such/place'),
                                    'current_name': GLib.Variant('s', 'a.txt')})
            expect_open_then_close(bus, 'save several files', 'SaveFiles',
                                   {'files': GLib.Variant('aay', [b'a.txt\0', b'b.txt\0'])})

            request = Request(bus, 'SaveFiles', {'files': GLib.Variant('aay', [b'../a.txt\0'])})
            iterate(30, lambda: request.response is not None)
            assert request.response == OTHER, 'path in a name gave %s' % request.response
            print('ok: path in a name is refused')

            assert process.poll() is None, 'aronnax exited with %s' % process.returncode
        finally:
            process.terminate()
            process.wait()


main()
