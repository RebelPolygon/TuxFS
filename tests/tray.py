#!/usr/bin/env python3
"""The icon in the system tray, with a panel of our own that behaves like that of a desktop.
Usage: tray.py BUILD-FOLDER. Needs Python's GObject and dbus-run-session; without them, there is nothing to do."""
import os, re, shutil, subprocess, sys, tempfile, time

try:
    import gi
    from gi.repository import Gio, GLib
except ImportError:
    print("tray.py: no GObject for Python, left out"); sys.exit(0)
ITEM, MENU, WATCHER = "org.kde.StatusNotifierItem", "com.canonical.dbusmenu", "org.kde.StatusNotifierWatcher"


class Panel:
    """What Plasma and others have: a list of icons, and a place where they are shown."""
    XML = f"""<node><interface name="{WATCHER}"><method name="RegisterStatusNotifierItem"><arg type="s"/></method>
      <property name="IsStatusNotifierHostRegistered" type="b" access="read"/><property name="ProtocolVersion" type="i" access="read"/>
      <signal name="StatusNotifierHostRegistered"/><signal name="StatusNotifierHostUnregistered"/></interface></node>"""

    def __init__(self, shows=True):
        self.bus, self.shows, self.items, self.signals, self.name = Gio.bus_get_sync(Gio.BusType.SESSION), shows, [], [], 0; self.on, self.deaf = {}, False
        self.bus.register_object("/StatusNotifierWatcher", Gio.DBusNodeInfo.new_for_xml(self.XML).interfaces[0], self.call, self.get, None)
        self.bus.signal_subscribe(None, None, None, None, None, Gio.DBusSignalFlags.NONE, lambda c, s, p, i, n, a: self.signals.append(n) if i in (ITEM, MENU) else None)

    def call(self, bus, sender, path, interface, method, args, invocation):
        if self.deaf: invocation.return_dbus_error("org.test.No", "No"); return
        self.items.append(args[0]); invocation.return_value(None)

    def get(self, bus, sender, path, interface, name):
        return GLib.Variant("b", self.shows) if name.startswith("Is") else GLib.Variant("i", 0)

    def start(self):
        self.name = Gio.bus_own_name_on_connection(self.bus, WATCHER, Gio.BusNameOwnerFlags.NONE, None, None)

    def stop(self):
        Gio.bus_unown_name(self.name); self.items.clear()

    def show(self, on):
        self.shows = on; self.bus.emit_signal(None, "/StatusNotifierWatcher", WATCHER, "StatusNotifierHost" + ("R" if on else "Unr") + "egistered", None)

    @staticmethod
    def wait(what, seconds=8):
        end = time.time() + seconds
        while not (got := what()) and time.time() < end:
            GLib.MainContext.default().iteration(False) or time.sleep(0.01)
        return got

    def there(self):
        """The icons that are on the bus now."""
        names = self.bus.call_sync("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "ListNames", None, None, 0, 2000, None).unpack()[0]
        return [i for i in self.items if i in names]

    def ask(self, item, path, interface, method, args=None):
        done = []
        self.bus.call(item, path, interface, method, args, None, 0, 5000, None, lambda b, r: done.append(r))
        self.wait(lambda: done); return self.bus.call_finish(done[0])

    def get_all(self, item):
        return self.ask(item, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "GetAll", GLib.Variant("(s)", (ITEM,))).unpack()[0]

    def menu(self, item):
        """{label: number}, with "off" for what cannot be chosen. As Plasma does it, that stays unless it is told anew."""
        all = self.ask(item, self.get_all(item)["Menu"], MENU, "GetLayout", GLib.Variant("(iias)", (0, -1, []))).unpack()[1][2]
        self.on |= {n: p["enabled"] for n, p, _ in all if "enabled" in p}
        return {p["label"]: n if self.on.get(n, True) else "off" for n, p, _ in all if "label" in p}

    def click(self, item, number):
        self.ask(item, self.get_all(item)["Menu"], MENU, "Event", GLib.Variant("(isvu)", (number, "clicked", GLib.Variant("i", 0), 0)))

    def activate(self, item):
        self.ask(item, "/StatusNotifierItem", ITEM, "Activate", GLib.Variant("(ii)", (0, 0)))


def main():
    build = os.path.abspath(sys.argv[1]); home = tempfile.mkdtemp(prefix="tray-"); bad = 0
    env = os.environ | {"HOME": home, "XDG_RUNTIME_DIR": home + "/run", "PASS": "test", "ANSWER": "1"}
    for name in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "TUXFS_HOME"): env.pop(name, None)
    os.makedirs(home + "/run"); os.chmod(home + "/run", 0o700)
    for v in ("One_two", "B"):
        os.mkdir(f"{home}/{v}"); subprocess.run([build + "/vaulttool", "create", f"{home}/{v}", "--logn", "10", "--fast"], env=env, check=True)
    open(home + "/log", "w").close(); panel = Panel()

    def is_(what, got, want):
        nonlocal bad
        ok = got == want; bad += not ok; print(f"{what:<72} ok" if ok else f"{what:<72} FAILED\n    got: {got}\n    not: {want}", flush=True)

    class Tool:
        def __init__(self, answer="1"):
            self.p = subprocess.Popen([build + "/twintool", "Tray", "bus"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env | {"ANSWER": answer})
            os.set_blocking(self.p.stdout.fileno(), False); self.rest = ""; self.answer()
        def answer(self):
            def read():
                try: self.rest += os.read(self.p.stdout.fileno(), 100000).decode()
                except BlockingIOError: pass
                return re.search(r"^\.\n", self.rest, re.M) or self.p.poll() is not None
            Panel.wait(read, 15); lines = re.split(r"^\.\n", self.rest, maxsplit=1, flags=re.M); self.rest = lines[1] if len(lines) > 1 else ""; return lines[0].split("\n")[:-1]
        def do(self, *words): self.p.stdin.write((" ".join(map(str, words)) + "\n").encode()); self.p.stdin.flush(); return self.answer()
        def ended(self, seconds=10): return Panel.wait(lambda: self.p.poll() is not None, seconds)

    t = Tool()
    for v in ("One_two", "B"): t.do("add", f"{home}/{v}")
    t.do("close"); is_("all is locked: closing the window ends the program", t.ended(), True)
    t = Tool("0"); t.do("unlock", "One_two"); told = t.do("close")
    is_("without a panel, closing while a vault is open asks", (told[:2], t.ended(1), t.do("state", "One_two")), (["Quit and lock “One_two”?", "“One_two” is still unlocked."], False, ["open"]))
    t.do("unlock", "B"); is_("  and so does quitting", (t.do("ask-to-quit")[:2], t.ended(1)), (["Quit and lock 2 vaults?", "“One_two”, “B” are still unlocked."], False)); t.p.kill(); t.ended()
    t = Tool(); t.do("unlock", "One_two"); t.do("close"); is_("  yes: it ends", t.ended(), True)

    panel.start(); t = Tool()
    is_("without any setting there is an icon like the panel, and closing leads there", (t.do("get", "tray"), t.do("get", "stay_in_tray"), [panel.get_all(i)["IconName"] for i in Panel.wait(panel.there) or []]), (["2"], ["1"], ["tuxfs-locked-symbolic"]))
    t.do("set", "volume", 50); is_("  only what was changed is stored", open(home + "/.config/tuxfs/settings.ini").read().split(), ["[tuxfs]", "volume=50"])
    t.do("close"); is_("  but not when all is locked: closing ends it", t.ended(), True)
    t = Tool("0"); t.do("set", "tray", 0); t.do("unlock", "B"); is_("no icon wanted: closing asks", (t.do("close")[:1], t.do("hidden")), (["Quit and lock “B”?"], ["no"]))
    t.do("set", "tray", 1); t.do("set", "stay_in_tray", 0); is_("the switch is off: closing asks", (t.do("close")[:1], t.do("hidden")), (["Quit and lock “B”?"], ["no"]))
    t.do("set", "stay_in_tray", 1); t.do("close"); is_("  on: it hides", t.do("hidden"), ["yes"]); t.do("lock", "B"); is_("  locked while hidden: it stays there", (t.ended(1), t.do("hidden")), (False, ["yes"])); t.do("quit"); is_("  nothing is open: quitting asks nothing", t.ended(), True); panel.items.clear(); t = Tool()
    is_("with one, the icon gets there", len(Panel.wait(panel.there) or []), 1); item = panel.there()[0]; p = panel.get_all(item)
    is_("  with all it takes", (p["Category"], p["Id"], p["Title"], p["Status"], p["ItemIsMenu"]), ("ApplicationStatus", "org.tuxfs.Tray", "TuxFS", "Active", False))
    looks = {}
    for n, name in enumerate(("colour", "panel", "white", "black"), 1):
        for state in ("locked", "open"):
            t.do("unlock" if state == "open" else "lock", "B"); t.do("set", "tray", n)
            want = lambda: (q := panel.get_all(item))["IconName"].split("-")[1] == state and q
            q = Panel.wait(want); f = f"{q['IconThemePath']}/{q['IconName']}.svg" if q else ""; looks[name, state] = (os.path.basename(f), open(f).read() if os.path.exists(f) else "")
    is_("each look, and each state, has a picture of its own", (len({s for _, s in looks.values()}), all(s.startswith("<svg") and "</svg>" in s for _, s in looks.values())), (8, True))
    is_("  the one like the panel can be given another colour", [(f.endswith("-symbolic.svg"), "ColorScheme-Text" in s) for (n, _), (f, s) in looks.items() if n == "panel"], [(True, True)] * 2)
    is_("  the white and the black one cannot", [(f.endswith("-symbolic.svg"), "ColorScheme-Text" in s) for (n, _), (f, s) in looks.items() if n in ("white", "black")], [(False, False)] * 4)

    t.do("lock", "B"); Panel.wait(lambda: panel.menu(item).get("Unlock “B”…"))
    is_("the menu", list(panel.menu(item)), ["Show TuxFS", "Unlock “One__two”…", "Unlock “B”…", "Lock all vaults", "Settings…", "Quit"])
    is_("  nothing to lock now", panel.menu(item)["Lock all vaults"], "off")
    old = panel.menu(item)["Unlock “B”…"]; panel.signals.clear(); t.do("unlock", "B")
    is_("  it follows the vaults, and says so", (bool(Panel.wait(lambda: "Lock “B”" in panel.menu(item))), "LayoutUpdated" in panel.signals, "NewIcon" in panel.signals, "NewToolTip" in panel.signals), (True, True, True, True))
    is_("  the state in words", panel.get_all(item)["ToolTip"][2:], ("TuxFS", "1 vault is open"))
    panel.click(item, old); is_("a click on what was there before does nothing", t.do("state", "B"), ["open"])
    panel.click(item, panel.menu(item)["Lock “B”"]); is_("locking one", bool(Panel.wait(lambda: t.do("state", "B") == ["locked"])), True)
    t.do("unlock", "B"); t.do("unlock", "One_two"); Panel.wait(lambda: "Lock “B”" in panel.menu(item)); panel.click(item, panel.menu(item)["Lock all vaults"])
    is_("locking all", bool(Panel.wait(lambda: t.do("state", "B") + t.do("state", "One_two") == ["locked"] * 2)), True)

    t.do("unlock", "B"); t.do("close")
    is_("closing the window only hides it, and the vault stays open", (t.do("hidden"), t.do("state", "B"), t.p.poll()), (["yes"], ["open"], None))
    panel.activate(item); is_("a click brings it back", bool(Panel.wait(lambda: t.do("hidden") == ["no"])), True)
    panel.activate(item); is_("  and the next one hides it again", bool(Panel.wait(lambda: t.do("hidden") == ["yes"])), True)
    panel.stop(); panel.start(); Panel.wait(panel.there)
    is_("the panel starts anew: the icon is there again, the window still hidden", (len(panel.there()), t.do("hidden")), (1, ["yes"])); item = panel.there()[0]
    panel.show(False); begin = time.time(); back = Panel.wait(lambda: t.do("hidden") == ["no"], 25)
    is_("nothing shows icons any more: the window comes back after a while", (bool(back), 6 < time.time() - begin < 20, t.do("state", "B")), (True, True, ["open"])); panel.show(True)
    t.do("set", "tray", 0); is_("switched off: it is gone", bool(Panel.wait(lambda: not panel.there())), True)
    t.do("set", "tray", 2); is_("  and on again", len(Panel.wait(panel.there) or []), 1); item = panel.there()[0]
    panel.click(item, panel.menu(item)["Quit"]); is_("quitting ends it", t.ended(), True)

    panel.deaf = True; panel.items.clear(); t = Tool(); t.do("unlock", "B"); begin = time.time(); t.do("close")
    is_("the panel does not take the icon: closing hides the window nevertheless", (t.do("hidden"), t.ended(1)), (["yes"], False)); back = Panel.wait(lambda: t.do("hidden") == ["no"], 25)
    is_("  and it comes back after a while, with the vault open", (bool(back), 6 < time.time() - begin < 20, t.do("state", "B")), (True, True, ["open"])); t.do("quit"); t.ended(); panel.deaf = False

    if os.access("/dev/fuse", os.R_OK | os.W_OK) and shutil.which("fusermount3"):
        folder = home + "/Vaults/B"; there = lambda: os.path.ismount(folder)
        def mounted(*args):
            t = Tool(*args); t.do("set", "tray", 0); t.do("unlock", "B"); t.do("store", "B", "/x"); t.do("act", "B", "mount")
            Panel.wait(there); Panel.wait(lambda: t.do("busy", "B") == ["no"]); return t        # the kernel is ready before we are
        t = mounted(); is_("a mounted vault", there(), True); t.do("close"); is_("  closing the window locks it as well", (t.ended(), there()), (True, False))
        t = mounted("0"); is_("quitting tells about the folder", t.do("ask-to-quit")[:2], ["Quit and lock “B”?", "“B” is still unlocked and mounted as a folder. Quitting unmounts and locks it."]); f = open(folder + "/x"); told = t.do("close")
        is_("a program uses a file of it: asks first", (told[:1], "python" in "".join(told[1:]), t.do("hidden"), there()), (["“B” is in use by other programs"], True, ["no"], True))
        f.close(); t.do("act", "B", "unmount"); Panel.wait(lambda: not there()); t.p.kill(); t.ended()
        t = mounted("wait"); f = open(folder + "/x"); told = t.do("close"); early = t.ended(2); f.close()
        is_("  closing the file there answers the question", (told[:1], early, t.ended(), there()), (["“B” is in use by other programs"], False, True, False))
        t = mounted(); t.do("set", "stay_for_mounted", 1); t.do("close"); is_("with the switch, it stays mounted without the window", (t.do("hidden"), there()), (["yes"], True))
        t.do("act", "B", "unmount"); is_("  until it is unmounted: then the program ends", (t.ended(), there()), (True, False))
        # by force, alone or together with what cleans up after it
        dead = lambda: folder in open("/proc/mounts").read()
        t = mounted(); t.p.kill(); is_("killed: neither the mount nor its folder is left", (t.ended(), bool(Panel.wait(lambda: not dead() and not os.path.exists(home + "/Vaults")))), (True, True))
        t = mounted(); helpers = subprocess.run(["pgrep", "-P", str(t.p.pid)], stdout=subprocess.PIPE, text=True).stdout.split()
        for pid in helpers: os.kill(int(pid), 9)        # these first, or they would still do it
        t.p.kill()
        t.ended(); is_("killed with its helper: the dead mount is left", dead(), True)
        t = Tool(); is_("  the next start takes it away", (dead(), os.path.exists(home + "/Vaults")), (False, False))
        t.do("unlock", "B"); t.do("act", "B", "mount"); Panel.wait(there); is_("  and the vault can be unlocked and mounted again, with its file", (t.do("state", "B"), open(folder + "/x").read()), (["open"], "important"))
        two = Tool(); is_("  another start leaves a living mount alone", there(), True); two.p.kill(); two.ended(); Panel.wait(lambda: t.do("busy", "B") == ["no"]); t.do("quit"); is_("  it quits", (t.ended(), there()), (True, False))
    else:
        print("no FUSE here: closing with a mounted vault is left out")
    shutil.rmtree(home, ignore_errors=True); return 1 if bad else 0


if __name__ == "__main__":
    if not os.environ.get("TUXFS_TEST_BUS"):        # a session bus of its own
        if not shutil.which("dbus-run-session"):
            print("tray.py: no dbus-run-session, left out"); sys.exit(0)
        os.environ["TUXFS_TEST_BUS"] = "1"; os.execvp("dbus-run-session", ["dbus-run-session", "--", sys.executable, *sys.argv])
    sys.exit(main())
