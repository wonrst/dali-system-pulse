#!/usr/bin/python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise the built application under xvfb-run and dbus-run-session."""

import ctypes
import re
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

WATCHER = "org.kde.StatusNotifierWatcher"
ITEM = "org.kde.StatusNotifierItem"
APP = "com.local.SystemPulse"


class Watcher(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/StatusNotifierWatcher")
        self.host = True
        self.item = None
        self.checked = False

    @dbus.service.method(WATCHER, in_signature="s", out_signature="", sender_keyword="sender")
    def RegisterStatusNotifierItem(self, path, sender):
        self.item = self.connection.get_object(sender, path)

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        assert (interface, name) == (WATCHER, "IsStatusNotifierHostRegistered")
        self.checked = True
        return dbus.Boolean(self.host)

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        return {"IsStatusNotifierHostRegistered": dbus.Boolean(self.host)}

    @dbus.service.signal(WATCHER, signature="")
    def StatusNotifierHostUnregistered(self):
        self.host = False


def wait_for(condition, description):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        while GLib.MainContext.default().iteration(False):
            pass
        result = condition()
        if result:
            return result
        time.sleep(0.03)
    raise AssertionError(f"Timed out waiting for {description}")


def dashboard():
    tree = subprocess.check_output(["xwininfo", "-root", "-tree"], text=True)
    match = re.search(r'(0x\w+) "System Pulse": \("System Pulse" "com\.local\.SystemPulse"\)', tree)
    return match and int(match[1], 16)


def exercise(executable, app, bus, watcher, x, show_on_start=False):
    def property_of_item(name):
        return watcher.item.Get(ITEM, name, dbus_interface=dbus.PROPERTIES_IFACE, timeout=2)

    def click(label):
        obj = bus.get_object(APP, property_of_item("Menu"))
        menu = dbus.Interface(obj, "com.canonical.dbusmenu")
        _, layout = menu.GetLayout(0, -1, [], timeout=2)
        items = {props.get("label"): item for item, props, _ in layout[2]}
        menu.Event(items[label], "clicked", 0, 0, timeout=2)

    def close_to_panel():
        x.ecore_x_window_delete_request_send(window)
        x.ecore_x_sync()
        wait_for(lambda: not x.ecore_x_window_visible_get(window), "close to panel")
        assert app.poll() is None

    window = wait_for(dashboard, "DALi window")
    wait_for(lambda: watcher.checked, "registration and host check")
    assert property_of_item("Status") == "Active"
    if show_on_start:
        wait_for(lambda: x.ecore_x_window_visible_get(window), "--show dashboard")
        # Keep dispatching D-Bus through the entrance animation and live updates.
        until = time.monotonic() + 3
        wait_for(lambda: app.poll() is not None or time.monotonic() >= until, "dashboard updates")
        assert app.poll() is None, f"--show exited with {app.returncode}"
        assert x.ecore_x_window_visible_get(window)
        assert "%" in property_of_item("XAyatanaLabel")
        click("Quit")
        assert app.wait(timeout=4) == 0
        return

    assert not x.ecore_x_window_visible_get(window)
    wait_for(lambda: "%" in property_of_item("XAyatanaLabel"), "live metrics")
    click("Pause")
    wait_for(lambda: property_of_item("XAyatanaLabel") == "Paused", "pause")
    click("Resume")
    wait_for(lambda: "%" in property_of_item("XAyatanaLabel"), "resume")
    click("Show")
    wait_for(lambda: x.ecore_x_window_visible_get(window), "Show")
    close_to_panel()
    subprocess.run([executable], check=True, timeout=4)
    wait_for(lambda: x.ecore_x_window_visible_get(window), "second launch")
    close_to_panel()

    bus.release_name(WATCHER)
    wait_for(lambda: x.ecore_x_window_visible_get(window), "watcher loss")
    watcher.checked = False
    watcher.item = None
    bus.request_name(WATCHER)
    wait_for(lambda: watcher.checked, "re-registration")
    assert property_of_item("Status") == "Active"
    close_to_panel()
    watcher.StatusNotifierHostUnregistered()
    wait_for(lambda: x.ecore_x_window_visible_get(window), "host loss")
    click("Quit")
    assert app.wait(timeout=4) == 0


@contextmanager
def launch(executable, *args):
    with tempfile.TemporaryFile() as log:
        app = subprocess.Popen([executable, *args], stdout=log, stderr=subprocess.STDOUT)
        try:
            yield app
        except Exception:
            log.seek(0)
            print(log.read().decode(errors="replace")[-4000:], file=sys.stderr)
            raise
        finally:
            if app.poll() is None:
                app.kill()
                app.wait()


def main(executable):
    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    if bus.name_has_owner(WATCHER) or bus.name_has_owner(APP):
        sys.exit("Run this test inside a private dbus-run-session.")
    x = ctypes.CDLL("libecore_x.so.1")
    if not x.ecore_x_init(None):
        sys.exit("Run this test with xvfb-run.")
    try:
        # With no panel the dashboard must be reachable and closable.
        with launch(executable) as app:
            window = wait_for(dashboard, "DALi window without a panel")
            wait_for(lambda: x.ecore_x_window_visible_get(window), "dashboard fallback")
            x.ecore_x_window_delete_request_send(window)
            x.ecore_x_sync()
            assert app.wait(timeout=4) == 0

        watcher = Watcher(bus)
        bus.request_name(WATCHER)
        with launch(executable, "--show") as app:
            exercise(executable, app, bus, watcher, x, show_on_start=True)
        watcher.checked = False
        watcher.item = None
        with launch(executable) as app:
            exercise(executable, app, bus, watcher, x)
    finally:
        x.ecore_x_shutdown()
    print("Desktop panel test passed")


if __name__ == "__main__":
    main(sys.argv[1])
