#!/usr/bin/env python3
"""Mac-like's app icons, made again from the MacTahoe icon theme by Vince Liuice (GPL-3.0):

    git clone https://github.com/vinceliuice/MacTahoe-icon-theme DIR && git -C DIR checkout COMMIT
    python3 -I packages/maclike/icons.py DIR

Takes the pictures of the apps in APPS, unchanged, and every name the theme knows each by, into assets/icons (apps.json: plugin/stillwater/
parts/icon_pack.hpp). Not taken: what is drawn after Apple's own marks and apps (the Finder's face, the App Store, Safari, Music, Photos,
iWork...), or has another company's mark for an app that isn't theirs. A licence for the drawing gives nobody those. Such an app's own icon goes on a tile instead, as every app's that isn't here.
"""
import json, os, shutil, sys

COMMIT = "839848b9"
# A picture's name in the theme, or another name it goes by there; after "=", names of ours for it.
APPS = """
firefox firefox-developer-edition google-chrome chromium brave vivaldi opera microsoft-edge librewolf zen-browser tor-browser waterfox
thunderbird evolution geary
visual-studio-code=code,code-url-handler,visual-studio-code-oss vscodium sublime-text atom zed emacs vim nvim android-studio
intellij-idea pycharm webstorm clion goland rider phpstorm datagrip rubymine eclipse arduino postman insomnia docker github-desktop gitkraken godot 
blender gimp inkscape krita darktable digikam figma scribus freecad kicad openscad lmms kdenlive shotcut openshot
davinci-resolve handbrake obs vlc mpv spotify rhythmbox lollypop clementine strawberry kodi stremio
discord slack telegram signal whatsapp element teams skype viber mattermost
steam lutris heroic minecraft prismlauncher retroarch playonlinux
org.libreoffice.LibreOffice.startcenter onlyoffice obsidian notion joplin typora logseq zotero calibre anki xournalpp okular
transmission qbittorrent deluge filezilla syncthing nextcloud dropbox bitwarden keepassxc 1password
virtualbox virt-manager vmware-workstation remmina anydesk teamviewer gparted wireshark
kitty alacritty com.mitchellh.ghostty terminator tilix utilities-terminal=xterm,uxterm,debian-xterm,debian-uxterm,mini.xterm accessories-calculator accessories-text-editor=org.gnome.TextEditor,gnome-text-editor
preferences-system=stillwater-settings utilities-system-monitor office-calendar timeshift btop htop
""".split()
# Drawn after Apple's.
APPLES = {"file-manager", "finder", "system-file-manager", "app-store", "softwarecenter", "safari", "music", "photos", "facetime", "messages", "mail", "siri", "launchpad",
          "pages", "numbers", "keynote", "quicktime", "preview", "maps", "notes", "reminders", "podcasts", "tv", "books", "news", "stocks", "home", "find-my"}


def main():
    theme, here = sys.argv[1], os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "assets", "icons")
    src, links = os.path.join(theme, "src/apps/scalable"), os.path.join(theme, "links/apps/scalable")

    def real(name):  # the picture a name ends at
        for _ in range(8):
            at = next((os.path.join(d, name) for d in (src, links) if os.path.lexists(os.path.join(d, name))), None)
            if not at:
                return None
            if not os.path.islink(at):
                return name if at.startswith(src) else None
            name = os.path.basename(os.readlink(at))
        return None

    names = {}
    for f in sorted(set(os.listdir(src)) | set(os.listdir(links))):
        # (A web app is one of a browser's: what it shows is its own site's.)
        if f.endswith(".svg") and not f.endswith("-Default.svg") and "gmail" not in f.lower() and (r := real(f)):
            names.setdefault(r, set()).add(f[:-4])
    icons, missing = {}, []
    for word in APPS:
        name, _, ours = word.partition("=")
        r = real(name + ".svg")
        if not r:
            missing.append(name)
        elif r[:-4] in APPLES or names[r] & {"finder", "safari", "app-store"}:
            print("left out, after Apple's:", name, "->", r)
        else:
            icons.setdefault(r, set(names[r])).update(n for n in ours.split(",") if n)
    taken = {n.lower() for v in icons.values() for n in v}
    for word in APPS:  # a name of ours is ours, whatever the theme has it for
        for n in word.partition("=")[2].split(","):
            for r, v in icons.items():
                if n and n in v and r != real(word.partition("=")[0] + ".svg"):
                    v.discard(n)
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    for r in icons:
        shutil.copyfile(os.path.join(src, r), os.path.join(out, r))
    for f in ("COPYING", "AUTHORS"):
        shutil.copyfile(os.path.join(theme, f), os.path.join(out, f))
    with open(os.path.join(out, "README"), "w") as f:
        f.write("App icons from the MacTahoe icon theme by Vince Liuice, commit " + COMMIT + ":\nhttps://github.com/vinceliuice/MacTahoe-icon-theme\n\n"
                "GPL-3.0: COPYING, AUTHORS. The pictures are unchanged; only some of them are here. apps.json, the names\nthe theme has each under, is made by packages/maclike/icons.py.\n")
    with open(os.path.join(out, "apps.json"), "w") as f:
        rows = ",\n".join("    %s: %s" % (json.dumps(r), json.dumps(sorted(v))) for r, v in sorted(icons.items()))
        f.write('{\n  "format": 1,\n  "tile": { "corner": 0.225, "margin": 0.055, "icon": 0.68, "light": "#fafafa", "dark": "#333336" },\n  "icons": {\n%s\n  }\n}\n' % rows)
    print(len(icons), "pictures,", len(taken), "names; not in the theme:", " ".join(missing))


main()
