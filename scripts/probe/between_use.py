"""The programs core_again.py types into and clicks on (USE=1): each says in its title what reached it, as "typed TEXT clicks N menus M frames F"."""
import os

page = """<!doctype html><title>typed  clicks 0 menus 0 frames 0</title><body style="margin:0;font:40px sans-serif;height:100vh"><input id=i autofocus style="font:40px sans-serif">
<script>let c=0,m=0,f=0;const say=()=>document.title=`typed ${i.value} clicks ${c} menus ${m} frames ${f}`;
i.oninput=say;addEventListener('click',()=>{c++;i.focus();say()});addEventListener('contextmenu',()=>{m++;say()});
(function t(){f++;requestAnimationFrame(t)})()</script>"""

gtk4 = """
import gi; gi.require_version('Gtk','4.0'); from gi.repository import Gtk, Gio
c=m=f=0
def up(a):
    w=Gtk.ApplicationWindow(application=a); b=Gtk.Box(orientation=1); e=Gtk.Entry(); l=Gtk.Label(label='x',vexpand=True); b.append(e); b.append(l); w.set_child(b)
    say=lambda *_: w.set_title(f'typed {e.get_text()} clicks {c} menus {m} frames {f}')
    def click(*_):
        global c; c+=1; e.grab_focus(); e.set_position(-1); say()
    def menu(g,n,x,y):
        global m; m+=1; p.popup(); say()
    def tick(*_):
        global f; f+=1; l.set_label(str(f)); return True
    g=Gio.Menu(); [g.append(t,None) for t in ('one','two')]; p=Gtk.PopoverMenu.new_from_model(g); p.set_parent(l)
    k=Gtk.GestureClick(); k.connect('pressed',click); l.add_controller(k); k=Gtk.GestureClick(button=3); k.connect('pressed',menu); l.add_controller(k)
    e.connect('changed',say); w.add_tick_callback(tick); say(); w.present(); e.grab_focus()
a=Gtk.Application(application_id='org.probe.use4'); a.connect('activate',up); a.run()
"""

gtk3 = """
import gi; gi.require_version('Gtk','3.0'); from gi.repository import Gtk, GLib
c=m=f=0; w=Gtk.Window(); b=Gtk.Box(orientation=1); e=Gtk.Entry(); l=Gtk.EventBox(vexpand=True); t=Gtk.Label(label='x'); l.add(t); b.add(e); b.add(l); w.add(b)
say=lambda *_: w.set_title(f'typed {e.get_text()} clicks {c} menus {m} frames {f}')
p=Gtk.Menu(); [p.append(Gtk.MenuItem(label=t)) for t in ('one','two')]; p.show_all()
def press(_,ev):
    global c,m
    if ev.button==3: m+=1; p.popup_at_pointer(ev)
    else: c+=1; e.grab_focus_without_selecting(); e.set_position(-1)
    say()
def tick(*_):
    global f; f+=1; t.set_label(str(f)); return True
l.connect('button-press-event',press); e.connect('changed',say); w.add_tick_callback(tick); say(); w.show_all(); e.grab_focus(); Gtk.main()
"""


def cases(run, chrome):
    open(f"{run}/home/use.html", "w").write(page)
    url = f"file://{run}/home/use.html"
    c = [a for a in chrome if a != "about:blank"]
    return {
        "chrome": (c + [f"--user-data-dir={run}/home/u1", "--ozone-platform=wayland", url], {}, "typed", 0),
        "chrome, X11": (c + [f"--user-data-dir={run}/home/u2", "--ozone-platform=x11", url], {}, "typed", 1),
        "gtk4": (["python3", "-c", gtk4], {}, "typed", 0),
        "gtk3": (["python3", "-c", gtk3], {}, "typed", 0),
        "gtk3, X11": (["python3", "-c", gtk3], {"GDK_BACKEND": "x11"}, "typed", 1),
    }


# MOVES=1: programs that draw all the time, on the graphics card; two pictures a moment apart must differ.
moving = {
    "egl": (["eglgears_wayland"], {}, "gears", 0),
    "glx": (["glxgears"], {}, "gears", 1),
    "vulkan": (["vkcube", "--wsi", "wayland"], {}, "cube", 0),
    "vulkan, mailbox": (["vkcube", "--wsi", "wayland", "--present_mode", "1"], {}, "cube", 0),
    "vulkan, second card": (["vkcube", "--wsi", "wayland", "--gpu_number", "1"], {}, "cube", 0),
    "vulkan, X11": (["vkcube", "--wsi", "xcb"], {}, "cube", 1),
    "vulkan, X11, unthrottled": (["vkcube", "--wsi", "xcb", "--present_mode", "0"], {}, "cube", 1),
    "video": (["mpv", "--no-config", "--vo=wlshm", "--loop", "av://lavfi:testsrc=size=640x360:rate=30"], {}, "mpv", 0),
    "video, gpu": (["mpv", "--no-config", "--vo=gpu-next", "--gpu-context=waylandvk", "--loop", "av://lavfi:testsrc=size=640x360:rate=30"], {}, "mpv", 0),
    # (vkcube on this machine's second card aborts in X11 when its window is resized, with or without any of this)
}

# Windows of several kinds: after the new core `msg windows` is to say the same of each.
states = """
import gi; gi.require_version('Gtk','4.0'); from gi.repository import Gtk, GLib
def up(a):
    ws=[]
    for n in ('plain','large','whole','dialog'):
        w=Gtk.ApplicationWindow(application=a,title='state '+n); w.set_child(Gtk.Label(label=n)); ws.append(w)
        if n=='dialog': w.set_transient_for(ws[0]); w.set_resizable(False)
    for i,w in enumerate(ws): GLib.timeout_add(300*i+1, lambda w=w: (w.present(), {'state large':w.maximize,'state whole':w.fullscreen}.get(w.get_title(),lambda:0)()) and False)
a=Gtk.Application(application_id='org.probe.states'); a.connect('activate',up); a.run()
"""
moving["states"] = (["python3", "-c", states], {}, "state dialog", 0)
