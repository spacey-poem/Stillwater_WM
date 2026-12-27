# A stand-in MPRIS player with a queue and a cover, for the lock screen's probes: mpris_player.py DIR
# What it is asked goes to DIR/player.log, a line each.
import os, sys, dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib
from PIL import Image
T = sys.argv[1]
im = Image.new("RGB", (300, 300), (30, 90, 160)); im.paste((240, 160, 60), (60, 60, 200, 200)); im.save(T + "/cover.png")
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
P, L, PR = "org.mpris.MediaPlayer2.Player", "org.mpris.MediaPlayer2.TrackList", "org.freedesktop.DBus.Properties"
ids = [dbus.ObjectPath("/t/%d" % i) for i in range(4)]
names = ["Night Ferry", "Slack Water", "Breakwater", "Low Tide, Late"]
names[0] = os.environ.get("PLAYER_TITLE", names[0])
def meta(i):
    return dbus.Dictionary({"mpris:trackid": ids[i], "xesam:title": names[i], "xesam:artist": dbus.Array(["Mira Vale"], "s"),
                            "mpris:length": dbus.Int64(240000000), "mpris:artUrl": "file://" + T + "/cover.png"}, "sv")
class Player(dbus.service.Object):
    status, at = "Playing", 0
    def props(self, i):
        if i == L: return {"Tracks": dbus.Array(ids, "o"), "CanEditTracks": False}
        if i == P: return {"PlaybackStatus": self.status, "Metadata": meta(self.at), "Position": dbus.Int64(90000000), "Rate": 1.0,
                "CanGoNext": True, "CanGoPrevious": True, "CanPlay": True, "CanPause": True, "CanSeek": True, "CanControl": True}
        return {"Identity": "Probe", "HasTrackList": True, "CanQuit": False, "CanRaise": False, "DesktopEntry": ""}
    @dbus.service.method(PR, "ss", "v")
    def Get(self, i, p): return self.props(i)[p]
    @dbus.service.method(PR, "s", "a{sv}")
    def GetAll(self, i): return self.props(i)
    @dbus.service.signal(PR, "sa{sv}as")
    def PropertiesChanged(self, i, c, x): pass
    def say(self, what):
        open(T + "/player.log", "a").write(what + "\n")
        self.PropertiesChanged(P, {"PlaybackStatus": self.status, "Metadata": meta(self.at)}, dbus.Array([], "s"))
    @dbus.service.method(P)
    def PlayPause(self): self.status = "Paused" if self.status == "Playing" else "Playing"; self.say(self.status)
    @dbus.service.method(P)
    def Pause(self): self.status = "Paused"; self.say(self.status)
    @dbus.service.method(P)
    def Next(self): self.at += 1; self.say("Next")
    @dbus.service.method(P)
    def Previous(self): self.at -= 1; self.say("Previous")
    @dbus.service.method(P, "ox")
    def SetPosition(self, t, us): self.say("SetPosition %d" % (us // 1000000))
    @dbus.service.method(L, "o")
    def GoTo(self, t): self.at = ids.index(t); self.say("GoTo " + t)
    @dbus.service.method(L, "ao", "aa{sv}")
    def GetTracksMetadata(self, t): return dbus.Array([meta(ids.index(x)) for x in t], "a{sv}")
b = dbus.SessionBus(); n = dbus.service.BusName("org.mpris.MediaPlayer2.probe", b)
Player(b, "/org/mpris/MediaPlayer2"); GLib.MainLoop().run()
