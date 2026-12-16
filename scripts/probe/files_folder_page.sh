#!/usr/bin/env bash
# A folder's item page in Files (tools/files-neo: folder_page.cpp, folder_survey.cpp), headless:
# a made-up ~/Downloads (an extracted archive beside its folder, a copy of a PDF, a stopped
# download, a file unused for months, pictures, a video) opened as its page with Shift+F10, then
# scrolled (PAGE=Projects/demo: a git repository with a CMake build instead; PAGE=Pictures: photos
# with EXIF over two years, a video, a copy, an old screenshot; PAGE=Games/acme: a Wine prefix with
# two programs in its Start menu; PAGE=Archive: a very large folder (sparse files: 18 GB on paper)
# with rebuildable build output and an old backup; PAGE=Desktop: 40 loose files of several kinds;
# a document's page: PAGE="Documents/Quarterly report Q3.pdf" (4 pages, tags, a note, its origin, the .docx
# beside it), Documents/notes.md (front matter), Documents/thumbnail.cpp, "Documents/Lease agreement 2027.docx"
# (FAKE_SOFFICE=1: a stand-in LibreOffice that hands back a PDF for it); a picture's page: PAGE="Pictures/2025 Lisbon/Tram 28.jpg"
# (EXIF with GPS, its raw and an edit beside it); a video's: PAGE=Videos/conference-talk.mp4 (two sound tracks,
# chapters, subtitles beside it; where it was left goes to the run's state/; mpv's own log is the run's mpv.log); an audio
# file's: PAGE="Music/Mira Vale/Harbour Lights/03 - Night Ferry.mp3" (its cover in it, timed lyrics, the album's other
# tracks beside it), PAGE="Music/Quiet Machines/Orbits.flac" (folder.jpg), PAGE="Recordings/Voice 2026-11-30 09.14.m4a" (no tags). An archive's:
# PAGE="Archives/Lisbon 2019.zip" (extracted beside it), "Archives/tidepool-2.4.1.tar.gz" (its .sha256), "Archives/Tax 2025.7z"
# (names encrypted, hunter2), "Archives/Static Harbor 04.cbz" (a comic book), "Archives/patch-notes.zip" (a name that climbs out).
# PAGE="Software/harbour-viewer_2.4.1-1_all.deb", "Software/org.gimp.GIMP.flatpakref", "Software/flathub-beta.flatpakrepo",
# "Software/Tide-2.1.0.flatpak" (packages; FAKE_FLATPAK=1 puts a stand-in flatpak on the PATH: Tide 2.0.3 installed, Flathub a remote).
# Windows programs: PAGE="Windows/Harbour Tide 2.1.msi", "Windows/acme-setup.exe" (its own prefix installed), "Windows/winemine.exe"
# (a log with missing DLLs; FAKE_WINETRICKS=1 puts a stand-in winetricks on the PATH that only records the verb),
# "Windows/nvngx_update.exe" (signed, when the machine has NVIDIA's Wine files). With CLICKS="x,y name ..." it also clicks those points (window-relative) and shoots
# after each: Review, a tick, Move to trash, the icon's Look popover, the terminal's bar. An entry
# "k:38.31.28,name" types evdev key codes instead (S before a code: with Shift).
# Answers and screenshots in /tmp/msc-files-folder/.
#   scripts/probe/files_folder_page.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
files="$root/build/tools/files-neo/stillwater-files-neo"
for f in "$plugin" "$files"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"

# Pictures with EXIF (PIL), a clip (ffmpeg), a Wine prefix with shortcuts: python, run with the home folder
cat >"$seed/media.py" <<'EOP'
import os, sys, struct, random, shutil, subprocess, time
home = sys.argv[1]
pics = os.path.join(home, "Pictures")
os.makedirs(os.path.join(pics, "2025 Lisbon"), exist_ok=True)
os.makedirs(os.path.join(pics, "Camera"), exist_ok=True)
try:
    from PIL import Image, ImageDraw
    random.seed(7)
    cams = [("Google", "Pixel 8 Pro"), ("Google", "Pixel 8 Pro"), ("NIKON CORPORATION", "D750")]
    for i in range(34):
        y, m = 2025 + (i // 17), 1 + (i * 5) % 12
        d = 1 + (i * 7) % 27
        w, h = (640, 480) if i % 3 else (480, 640)
        img = Image.new("RGB", (w, h), (40 + (i * 37) % 200, 60 + (i * 53) % 180, 90 + (i * 29) % 160))
        dr = ImageDraw.Draw(img)
        for k in range(6):
            x0, y0 = random.randint(0, w), random.randint(0, h)
            r = random.randint(30, 160)
            dr.ellipse([x0 - r, y0 - r, x0 + r, y0 + r], fill=(random.randint(60, 255), random.randint(60, 255), random.randint(60, 255)))
        ex = Image.Exif()
        mk, md = cams[i % 3]
        ex[0x010F] = mk
        ex[0x0110] = md
        ex.get_ifd(0x8769)[0x9003] = "%04d:%02d:%02d 1%d:2%d:00" % (y, m, d, i % 10, i % 10)
        sub = "2025 Lisbon" if i < 10 else "Camera"
        img.save(os.path.join(pics, sub, "DSC_%04d.jpg" % (100 + i)), exif=ex, quality=80)
    # named by date, no EXIF; an old screenshot; a copy
    Image.new("RGB", (800, 450), (230, 120, 60)).save(os.path.join(pics, "IMG_20260301_101500.png"))
    Image.new("RGB", (1280, 720), (30, 30, 40)).save(os.path.join(pics, "Screenshot from 2026-02-02 09-00-00.png"))
    shutil.copy(os.path.join(pics, "Camera", "DSC_0120.jpg"), os.path.join(pics, "DSC_0120 (copy).jpg"))
except Exception as e:
    print("PIL:", e)
subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=duration=2:size=320x240:rate=15",
                "-pix_fmt", "yuv420p", os.path.join(pics, "VID_20261210_183000.mp4")])

# A picture's page: a street at dusk with its camera, lens, exposure and where it was taken; its raw
# file and an edited copy beside it; tags and a note
try:
    from PIL import Image, ImageDraw
    W, H = 2400, 1600
    img = Image.new("RGB", (W, H))
    dr = ImageDraw.Draw(img)
    for yy in range(H):
        t = yy / H
        dr.line([(0, yy), (W, yy)], fill=(int(43 + 190 * t), int(58 + 70 * t), int(116 - 40 * t)))
    dr.ellipse([1700, 700, 1900, 900], fill=(255, 227, 163))
    cols = [(242, 208, 164), (233, 160, 107), (127, 178, 201), (244, 227, 195), (215, 116, 91), (159, 195, 165), (240, 195, 107)]
    for i in range(7):
        x0, hh = 60 + i * 335, 560 + (i * 97) % 330
        dr.rectangle([x0, H - hh, x0 + 300, H], fill=cols[i])
        for r in range(4):
            for k in range(3):
                lit = (r + k + i) % 3 == 0
                dr.rounded_rectangle([x0 + 30 + k * 90, H - hh + 60 + r * 125, x0 + 90 + k * 90, H - hh + 145 + r * 125], 26,
                                     fill=(255, 216, 138) if lit else (59, 47, 63))
    dr.rectangle([0, H - 100, W, H], fill=(74, 59, 63))
    dr.rounded_rectangle([780, H - 330, 1400, H - 110], 40, fill=(242, 194, 48))
    dr.rounded_rectangle([840, H - 300, 1340, H - 210], 14, fill=(127, 178, 201))
    ex = Image.Exif()
    ex[0x010F] = "NIKON CORPORATION"
    ex[0x0110] = "NIKON D750"
    ex[0x0112] = 1
    e2 = ex.get_ifd(0x8769)
    e2[0x9003] = "2025:06:14 18:22:05"
    e2[0x829A] = 1 / 250
    e2[0x829D] = 1.8
    e2[0x8827] = 200
    e2[0x920A] = 50.0
    e2[0x9209] = 16
    e2[0xA434] = "AF-S Nikkor 50mm f/1.8G"
    g = ex.get_ifd(0x8825)
    g[1] = "N"; g[2] = (38.0, 42.0, 42.5); g[3] = "W"; g[4] = (9.0, 8.0, 11.8)
    tram = os.path.join(pics, "2025 Lisbon", "Tram 28.jpg")
    img.save(tram, exif=ex, quality=88)
    img.resize((1200, 800)).save(os.path.join(pics, "2025 Lisbon", "Tram 28-edit.jpg"), quality=85)
    open(os.path.join(pics, "2025 Lisbon", "Tram 28.NEF"), "wb").write(b"II*\0" + b"\0" * 64)
    os.setxattr(tram, "user.xdg.tags", b"Holiday,Print")
    os.setxattr(tram, "user.xdg.comment", "Tram 28 at Graça, the evening before we left.".encode())
except Exception as e:
    print("PIL (Tram 28):", e)

# A video's page: a 40 s talk with two sound tracks, three chapters and English subtitles beside it
vids = os.path.join(home, "Videos")
os.makedirs(vids, exist_ok=True)
chap = os.path.join(vids, ".chapters.txt")
open(chap, "w").write(";FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=12000\ntitle=Welcome\n"
                      "[CHAPTER]\nTIMEBASE=1/1000\nSTART=12000\nEND=27000\ntitle=Why a plugin layer\n"
                      "[CHAPTER]\nTIMEBASE=1/1000\nSTART=27000\nEND=40000\ntitle=Hot reload, live\n")
talk = os.path.join(vids, "conference-talk.mp4")
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc2=duration=40:size=1280x720:rate=30",
                "-f", "lavfi", "-i", "sine=f=330:duration=40", "-f", "lavfi", "-i", "sine=f=550:duration=40", "-i", chap,
                "-map", "0", "-map", "1", "-map", "2", "-map_metadata", "3", "-c:v", "libx264", "-preset", "ultrafast",
                "-pix_fmt", "yuv420p", "-c:a", "aac", "-metadata:s:a:0", "language=eng", "-metadata:s:a:1", "language=eng",
                "-metadata:s:a:1", "title=Commentary", "-metadata", "creation_time=2026-10-09T17:00:00Z", talk])
os.remove(chap)
open(os.path.join(vids, "conference-talk.en.srt"), "w").write(
    "1\n00:00:01,000 --> 00:00:11,000\nThanks for coming, everyone.\n\n2\n00:00:12,000 --> 00:00:26,000\nSo why split the compositor at all?\n")
os.setxattr(talk, "user.xdg.tags", b"Talks,Watch later")
os.setxattr(talk, "user.xdg.origin.url", b"https://media.example.org/talks/2026/stillwater.mp4")

# Audio pages: an album of three tagged MP3s (the third with its cover in it, timed lyrics beside it,
# ReplayGain), a 24-bit FLAC whose cover is folder.jpg beside it, a 12-minute voice memo with no tags
alb = os.path.join(home, "Music", "Mira Vale", "Harbour Lights")
os.makedirs(alb, exist_ok=True)
cov = os.path.join(alb, ".cover-src.jpg")
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "gradients=s=600x600:c0=0x0f2a4a:c1=0xe06c4f:c2=0xf4b860:n=3:seed=4",
                "-frames:v", "1", cov])
for n, title, f in ((1, "Low Tide", 262), (2, "Signal Fires", 330), (3, "Night Ferry", 440)):
    out = os.path.join(alb, "%02d - %s.mp3" % (n, title))
    args = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
            "aevalsrc=0.4*sin(2*PI*%d*t)*(0.5+0.5*sin(2*PI*0.4*t)):s=44100:d=30" % f]
    if n == 3: args += ["-i", cov, "-map", "0:a", "-map", "1:v", "-c:v", "copy", "-disposition:v:0", "attached_pic"]
    args += ["-c:a", "libmp3lame", "-b:a", "320k", "-id3v2_version", "3",
             "-metadata", "title=" + title, "-metadata", "artist=Mira Vale", "-metadata", "album=Harbour Lights",
             "-metadata", "album_artist=Mira Vale", "-metadata", "track=%d/11" % n, "-metadata", "disc=1/1",
             "-metadata", "date=2024", "-metadata", "genre=Indie folk", "-metadata", "composer=M. Vale",
             "-metadata", "REPLAYGAIN_TRACK_GAIN=-7.20 dB", "-metadata", "REPLAYGAIN_ALBUM_GAIN=-6.80 dB", out]
    subprocess.run(args)
os.remove(cov)
open(os.path.join(alb, "03 - Night Ferry.lrc"), "w").write(
    "[ar:Mira Vale]\n[ti:Night Ferry]\n[00:01.00]The last boat leaves at ten\n[00:06.00]and the water keeps its own time\n"
    "[00:11.00]lights on the harbour wall\n[00:16.00]count us out, one by one\n[00:21.00]and the ferry turns for home\n[00:26.00]la la la\n")
os.setxattr(os.path.join(alb, "03 - Night Ferry.mp3"), "user.xdg.tags", b"Road trip")
qm = os.path.join(home, "Music", "Quiet Machines")
os.makedirs(qm, exist_ok=True)
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "aevalsrc=0.3*sin(2*PI*220*t)+0.2*sin(2*PI*331*t):s=96000:d=20",
                "-c:a", "flac", "-sample_fmt", "s32", "-bits_per_raw_sample", "24", "-metadata", "TITLE=Orbits",
                "-metadata", "TRACKNUMBER=1", "-metadata", "GENRE=Ambient", "-metadata", "COMMENT=Bandcamp", os.path.join(qm, "Orbits.flac")])
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "mandelbrot=s=500x500", "-frames:v", "1", os.path.join(qm, "folder.jpg")])
rec = os.path.join(home, "Recordings")
os.makedirs(rec, exist_ok=True)
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "anoisesrc=d=720:c=pink:a=0.05", "-ac", "1", "-ar", "48000",
                "-c:a", "aac", "-b:a", "48k", "-metadata", "creation_time=2026-11-30T09:14:00Z", os.path.join(rec, "Voice 2026-11-30 09.14.m4a")])

# Archives: photos already extracted beside them, a tarball with its checksum, a 7z with its names encrypted
# (password hunter2), a comic book with ComicInfo.xml, a zip with a name that climbs out
import zipfile, tarfile, hashlib
arc = os.path.join(home, "Archives")
ph = os.path.join(arc, "Lisbon 2019")
os.makedirs(ph, exist_ok=True)
for i, hue in enumerate((10, 60, 120, 200, 260, 320)):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "gradients=s=640x480:seed=%d" % (i + 3), "-frames:v", "1",
                    os.path.join(ph, "IMG_%d.jpg" % (2041 + i))])
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc2=duration=3:size=640x360:rate=15", "-pix_fmt", "yuv420p",
                os.path.join(ph, "VID_2053.mp4")])
with zipfile.ZipFile(os.path.join(arc, "Lisbon 2019.zip"), "w") as z:
    for n in sorted(os.listdir(ph)): z.write(os.path.join(ph, n), n)
tp = os.path.join(home, ".seed-tidepool", "tidepool-2.4.1")
for rel, body in (("README.md", "# tidepool\n\nA small, fast tide-table engine.\n\n    cmake -S . -B build && cmake --build build\n"),
                  ("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tidepool C)\nadd_executable(tidepool src/main.c src/engine.c)\n"),
                  ("src/main.c", "#include \"engine.h\"\n\nint main(int argc, char **argv) {\n    return tp_run(argc, argv);\n}\n"),
                  ("src/engine.c", "/* engine */\n" * 4000), ("src/engine.h", "int tp_run(int, char **);\n"),
                  ("docs/manual.md", "# Manual\n" + "Tides come in and go out.\n" * 2000), ("build.sh", "#!/bin/sh\ncmake -S . -B build\n")):
    os.makedirs(os.path.dirname(os.path.join(tp, rel)), exist_ok=True)
    open(os.path.join(tp, rel), "w").write(body)
tgz = os.path.join(arc, "tidepool-2.4.1.tar.gz")
with tarfile.open(tgz, "w:gz") as t: t.add(tp, "tidepool-2.4.1")
open(tgz + ".sha256", "w").write(hashlib.sha256(open(tgz, "rb").read()).hexdigest() + "  tidepool-2.4.1.tar.gz\n")
tax = os.path.join(home, ".seed-tax")
os.makedirs(os.path.join(tax, "Receipts"), exist_ok=True)
open(os.path.join(tax, "Notes.txt"), "w").write("Filed 27 Feb.\nRefund expected in April.\nKeep receipts until 2032.\n")
shutil.copy(os.path.join(home, "Documents", "Quarterly report Q3.pdf"), os.path.join(tax, "Return 2025.pdf")) if os.path.exists(os.path.join(home, "Documents", "Quarterly report Q3.pdf")) else open(os.path.join(tax, "Return 2025.pdf"), "w").write("%PDF-1.4")
open(os.path.join(tax, "Receipts", "scans-q4.pdf"), "wb").write(os.urandom(200000))
subprocess.run(["7z", "a", "-bso0", "-bsp0", "-phunter2", "-mhe=on", os.path.join(arc, "Tax 2025.7z"), "."], cwd=tax)
cb = os.path.join(home, ".seed-comic")
os.makedirs(cb, exist_ok=True)
for p in range(1, 13):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "mandelbrot=s=400x600:start_scale=%f" % (3.0 / p), "-frames:v", "1",
                    os.path.join(cb, "page-%02d.jpg" % p)])
open(os.path.join(cb, "ComicInfo.xml"), "w").write("<?xml version=\"1.0\"?><ComicInfo><Series>Static Harbor</Series><Number>4</Number>"
    "<Writer>J. Okafor</Writer><Penciller>R. Lind</Penciller><Year>2025</Year><Month>8</Month></ComicInfo>")
with zipfile.ZipFile(os.path.join(arc, "Static Harbor 04.cbz"), "w", zipfile.ZIP_STORED) as z:
    for n in sorted(os.listdir(cb)): z.write(os.path.join(cb, n), n)
with zipfile.ZipFile(os.path.join(arc, "patch-notes.zip"), "w") as z:
    z.writestr("notes.txt", "Fixes.\n")
    z.writestr("../../.bashrc", "echo pwned\n")

# Software: a .deb (an app with its icon, a command, a service, a script that adds a software source), a Flathub
# reference, a Flatpak repository file and a bundle (OSTree's superblock, made with GLib)
sw = os.path.join(home, "Software")
os.makedirs(sw, exist_ok=True)
pk = os.path.join(home, ".seed-deb")
for rel, body in (("DEBIAN/control", "Package: harbour-viewer\nVersion: 2.4.1-1\nArchitecture: all\nMaintainer: Harbour Labs <dev@harbour.example>\n"
                   "Installed-Size: 4210\nHomepage: https://harbour.example\nDescription: Charts and tide tables for small harbours\n"
                   " Harbour Viewer shows the charts of your harbour with the tides drawn over them,\n and warns before the water gets too low for your keel.\n"),
                  ("DEBIAN/postinst", "#!/bin/sh\nset -e\nif [ \"$1\" = configure ]; then\n  echo 'deb https://apt.harbour.example stable main' > /etc/apt/sources.list.d/harbour.list\n"
                   "  update-desktop-database -q || true\nfi\n"),
                  ("DEBIAN/prerm", "#!/bin/sh\nsystemctl stop harbour-sync.service || true\n"),
                  ("usr/bin/harbour-viewer", "#!/bin/sh\nexec /usr/share/harbour-viewer/run\n"),
                  ("usr/bin/harbour-sync", "#!/bin/sh\n"),
                  ("usr/share/applications/harbour-viewer.desktop", "[Desktop Entry]\nType=Application\nName=Harbour Viewer\nIcon=harbour-viewer\nExec=harbour-viewer\n"),
                  ("usr/lib/systemd/system/harbour-sync.service", "[Service]\nExecStart=/usr/bin/harbour-sync\n")):
    os.makedirs(os.path.dirname(os.path.join(pk, rel)), exist_ok=True)
    open(os.path.join(pk, rel), "w").write(body)
for i in range(40):
    os.makedirs(os.path.join(pk, "usr/share/harbour-viewer/charts"), exist_ok=True)
    open(os.path.join(pk, "usr/share/harbour-viewer/charts", "chart-%02d.dat" % i), "wb").write(os.urandom(2000))
os.makedirs(os.path.join(pk, "usr/share/icons/hicolor/256x256/apps"), exist_ok=True)
subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "gradients=s=256x256:seed=7", "-frames:v", "1",
                os.path.join(pk, "usr/share/icons/hicolor/256x256/apps/harbour-viewer.png")])
for x in ("DEBIAN/postinst", "DEBIAN/prerm", "usr/bin/harbour-viewer", "usr/bin/harbour-sync"): os.chmod(os.path.join(pk, x), 0o755)
subprocess.run(["dpkg-deb", "--root-owner-group", "-Zxz", "--build", pk, os.path.join(sw, "harbour-viewer_2.4.1-1_all.deb")], stdout=subprocess.DEVNULL)
open(os.path.join(sw, "org.gimp.GIMP.flatpakref"), "w").write(
    "[Flatpak Ref]\nTitle=GNU Image Manipulation Program\nName=org.gimp.GIMP\nBranch=stable\nUrl=https://dl.flathub.org/repo/\n"
    "SuggestRemoteName=flathub\nHomepage=https://www.gimp.org/\nComment=Create images and edit photographs\n"
    "Description=GIMP is a cross-platform image editor.\nIsRuntime=false\nGPGKey=mQINBFlD2sABEADsiUZUOYBg1UdDaWkEdJYkTSZD68214m8Q1fbrP5AptaUf\n"
    "RuntimeRepo=https://dl.flathub.org/repo/flathub.flatpakrepo\n")
open(os.path.join(sw, "flathub-beta.flatpakrepo"), "w").write(
    "[Flatpak Repo]\nTitle=Flathub beta\nUrl=https://dl.flathub.org/beta-repo/\nHomepage=https://flathub.org/\n"
    "Comment=Beta builds of Flatpak applications\nGPGKey=mQINBFlD2sABEADsiUZUOYBg1UdDaWkEdJYkTSZD68214m8Q1fbrP5AptaUf\n")
try:
    import gzip
    import gi
    gi.require_version('GLib', '2.0')
    from gi.repository import GLib
    icon = os.path.join(home, ".seed-tide.png")
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "mandelbrot=s=128x128", "-frames:v", "1", icon])
    appdata = gzip.compress(b'<component type="desktop-application"><id>org.example.Tide</id><name>Tide</name><summary>Tide tables for the coast</summary>'
        b'<developer id="x"><name>Harbour Labs</name></developer><project_license>GPL-3.0-or-later</project_license>'
        b'<description><p>Tide shows high and low water for any harbour, with a chart of the day.</p></description>'
        b'<url type="homepage">https://tide.example</url><releases><release version="2.1.0"/></releases></component>')
    meta = {'ref': GLib.Variant('s', 'app/org.example.Tide/x86_64/stable'), 'origin': GLib.Variant('s', 'https://tide.example/repo/'),
            'runtime-repo': GLib.Variant('s', 'https://dl.flathub.org/repo/flathub.flatpakrepo'),
            'metadata': GLib.Variant('s', '[Application]\nname=org.example.Tide\nruntime=org.gnome.Platform/x86_64/47\n\n[Context]\n'
                                     'shared=network;ipc;\nsockets=wayland;pulseaudio;\nfilesystems=home;xdg-download:ro;\n'),
            'appdata': GLib.Variant('ay', appdata), 'icon-128': GLib.Variant('ay', open(icon, 'rb').read()),
            'installed-size': GLib.Variant('t', struct.unpack('<Q', struct.pack('>Q', 18 * 1024 * 1024))[0])}
    commit = ({}, b'', [], 'Tide 2.1.0', '', 0, b'\1' * 32, b'\2' * 32)
    v = GLib.Variant('(a{sv}tayay(a{sv}aya(say)sstayay)aya(uayttay)a(yaytt))', (meta, 0, b'', b'\3' * 32, commit, [], [], []))
    open(os.path.join(sw, "Tide-2.1.0.flatpak"), "wb").write(v.get_data_as_bytes().get_data())
except Exception as e:
    print("no bundle:", e)

# A Wine prefix: drive_c, the registry's two lines that matter, two of Wine's own programs, their shortcuts
pfx = os.path.join(home, "Games", "acme")
wbin = "/usr/lib/x86_64-linux-gnu/wine/x86_64-windows"
for name, folder in (("notepad.exe", "Acme Notes"), ("winemine.exe", "Acme Mines")):
    dst = os.path.join(pfx, "drive_c", "Program Files", folder)
    os.makedirs(dst, exist_ok=True)
    src = os.path.join(wbin, name)
    if os.path.exists(src): shutil.copy(src, os.path.join(dst, name))
    else: open(os.path.join(dst, name), "wb").write(b"MZ")
open(os.path.join(pfx, "system.reg"), "w").write(
    "WINE REGISTRY Version 2\n#arch=win64\n\n[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion] 1\n\"ProductName\"=\"Microsoft Windows 10\"\n")
open(os.path.join(pfx, "user.reg"), "w").write("WINE REGISTRY Version 2\n#arch=win64\n")
open(os.path.join(pfx, ".stillwater-runner"), "w").write("wine /usr/bin/wine\n")
def lnk(target):
    hdr = struct.pack("<I16sI", 0x4C, b"\x01" * 16, 0x2) + b"\0" * (0x4C - 24)
    head, vol = 0x1C, 0x11
    base = head + vol
    suffix = base + len(target) + 1
    li = struct.pack("<7I", suffix + 1, head, 1, head, base, 0, suffix) + struct.pack("<4I", vol, 3, 0, 0x10) + b"\0" + target.encode() + b"\0\0"
    return hdr + li
menu = os.path.join(pfx, "drive_c", "ProgramData", "Microsoft", "Windows", "Start Menu", "Programs", "Acme")
os.makedirs(menu, exist_ok=True)
open(os.path.join(menu, "Acme Notes.lnk"), "wb").write(lnk("C:\\Program Files\\Acme Notes\\notepad.exe"))
open(os.path.join(menu, "Acme Mines.lnk"), "wb").write(lnk("C:\\Program Files\\Acme Mines\\winemine.exe"))
open(os.path.join(menu, "Uninstall Acme.lnk"), "wb").write(lnk("C:\\Program Files\\Acme Notes\\notepad.exe"))

# Windows programs: an .msi (its summary information), an installer whose own prefix holds what it installed,
# a program whose last run left a log (missing DLLs, a crash), NVIDIA's signed updater when the machine has it
win = os.path.join(home, "Windows")
os.makedirs(win, exist_ok=True)
def winexe(name, dst):
    src = os.path.join(wbin, name)
    if os.path.exists(src): shutil.copy(src, dst)
    else: open(dst, "wb").write(b"MZ" + b"\0" * 62)
winexe("notepad.exe", os.path.join(win, "acme-setup.exe"))
winexe("winemine.exe", os.path.join(win, "winemine.exe"))
nv = "/usr/lib/x86_64-linux-gnu/nvidia/wine/nvngx_update.exe"
if os.path.exists(nv): shutil.copy(nv, os.path.join(win, "nvngx_update.exe"))
own = os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.join(home, ".local", "share"), "stillwater", "windows", "acme-setup")
for name, folder in (("notepad.exe", "Acme Notes"), ("winemine.exe", "Acme Mines")):
    dst = os.path.join(own, "drive_c", "Program Files", folder)
    os.makedirs(dst, exist_ok=True)
    winexe(name, os.path.join(dst, name))
open(os.path.join(own, "system.reg"), "w").write(
    "WINE REGISTRY Version 2\n#arch=win64\n\n[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion] 1\n\"ProductName\"=\"Microsoft Windows 10\"\n")
open(os.path.join(own, ".stillwater-runner"), "w").write("wine /usr/bin/wine\n")
om = os.path.join(own, "drive_c", "ProgramData", "Microsoft", "Windows", "Start Menu", "Programs", "Acme")
os.makedirs(om, exist_ok=True)
open(os.path.join(om, "Acme Notes.lnk"), "wb").write(lnk("C:\\Program Files\\Acme Notes\\notepad.exe"))
open(os.path.join(om, "Acme Mines.lnk"), "wb").write(lnk("C:\\Program Files\\Acme Mines\\winemine.exe"))
logs = os.path.join(os.environ.get("XDG_STATE_HOME") or os.path.join(home, ".local", "state"), "stillwater", "windows")
os.makedirs(logs, exist_ok=True)
open(os.path.join(logs, "winemine.log"), "w").write(
    "wine: created the configuration directory '/home/user/.local/share/stillwater/windows/shared-wine'\n"
    "0024:err:module:import_dll Library MSVCP140.dll (which is needed by L\"C:\\\\windows\\\\winemine.exe\") not found\n"
    "0024:err:module:import_dll Library VCRUNTIME140.dll (which is needed by L\"C:\\\\windows\\\\winemine.exe\") not found\n"
    "0024:err:module:import_dll Library d3dx9_43.dll (which is needed by L\"C:\\\\windows\\\\winemine.exe\") not found\n"
    "0024:err:module:loader_init Importing dlls for L\"C:\\\\windows\\\\winemine.exe\" failed, status c0000135\n")
def msi(path, product, maker, comments, plat):
    def lpstr(s):
        b = s.encode('cp1252') + b'\0'
        return struct.pack('<II', 0x1E, len(b)) + b + b'\0' * ((4 - len(b) % 4) % 4)
    ft = int((1764000000 + 11644473600) * 10**7)
    props = [(1, struct.pack('<IhH', 2, 1252, 0)), (2, lpstr('Installation Database')), (3, lpstr(product)),
             (4, lpstr(maker)), (6, lpstr(comments)), (7, lpstr(plat)),
             (12, struct.pack('<IQ', 0x40, ft)), (18, lpstr('Windows Installer XML Toolset (3.14)'))]
    body, offs = b'', []
    base = 8 + 8 * len(props)
    for pid, data in props:
        offs.append((pid, base + len(body)))
        body += data
    section = struct.pack('<II', base + len(body), len(props)) + b''.join(struct.pack('<II', p, o) for p, o in offs) + body
    fmtid = bytes.fromhex('e0859ff2f94f6810ab9108002b27b3d9')
    ps = struct.pack('<HHI', 0xFFFE, 0, 0x00020006) + b'\0' * 16 + struct.pack('<I', 1) + fmtid + struct.pack('<I', 48) + section
    nmini = (len(ps) + 63) // 64
    mini = ps + b'\0' * (nmini * 64 - len(ps))
    nms = (len(mini) + 511) // 512
    END, FREE, FATS = 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFD
    fat = [FATS, END, END] + [3 + i + 1 for i in range(nms - 1)] + [END]
    fat += [FREE] * (128 - len(fat))
    minifat = [i + 1 for i in range(nmini - 1)] + [END]
    minifat += [FREE] * (128 - len(minifat))
    def entry(name, typ, child, start, size):
        n = (name + '\0').encode('utf-16-le')
        return n + b'\0' * (64 - len(n)) + struct.pack('<HBBIII', len(n), typ, 1, FREE, FREE, child) + b'\0' * 16 + struct.pack('<IIIIIII', 0, 0, 0, 0, 0, start, size) + b'\0' * 4
    dirs = entry('Root Entry', 5, 1, 3, len(mini)) + entry('\x05SummaryInformation', 2, FREE, 0, len(ps)) + b'\0' * 256
    hdr = bytes.fromhex('d0cf11e0a1b11ae1') + b'\0' * 16 + struct.pack('<HHHHH', 0x3E, 3, 0xFFFE, 9, 6) + b'\0' * 6
    hdr += struct.pack('<IIIIIIIII', 0, 1, 1, 0, 4096, 2, 1, END, 0) + struct.pack('<I', 0) + struct.pack('<I', FREE) * 108
    out = hdr + struct.pack('<128I', *fat) + dirs + struct.pack('<128I', *minifat) + mini + b'\0' * (nms * 512 - len(mini))
    open(path, 'wb').write(out)
msi(os.path.join(win, "Harbour Tide 2.1.msi"), "Harbour Tide 2.1", "Harbour Labs",
    "Tide tables and charts for the coast, offline.", "x64;1033,1031")

# A very large folder: sparse files (their size on paper, no disk)
now = time.time()
def sparse(rel, gb, days=0):
    p = os.path.join(home, "Archive", rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f: f.truncate(int(gb * (1 << 30)))
    os.utime(p, (now - days * 86400, now - days * 86400))
def small(rel, text="x"):
    p = os.path.join(home, "Archive", rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    open(p, "w").write(text)
sparse("VMs/win11.qcow2", 8, 400)
sparse("VMs/fedora-43.qcow2", 3, 20)
small("VMs/notes.txt")
sparse("backup-2022.tar.zst", 2.5, 500)
small("Projects/web/package.json", "{}")
sparse("Projects/web/node_modules/esbuild/bin/esbuild", 0.6)
sparse("Projects/web/node_modules/typescript/lib/typescript.js", 0.3)
small("Projects/game/Cargo.toml", "[package]")
small("Projects/game/target/CACHEDIR.TAG", "Signature: 8a477f597d28d172789f06886806bc55")
sparse("Projects/game/target/debug/game", 1.2)
small("Projects/game/src/main.rs", "fn main() {}")
small("Projects/tool/CMakeLists.txt", "project(tool)")
small("Projects/tool/build/CMakeCache.txt", "#")
sparse("Projects/tool/build/tool.o", 0.4)
for i in range(6): sparse("Photos/2019/IMG_%04d.jpg" % i, 0.05, 900)
for i in range(4): sparse("Music/album/track%d.flac" % i, 0.04, 300)
sparse("Videos/talk.mkv", 1.6, 60)

# An unsorted Desktop: loose files of many kinds
desk = os.path.join(home, "Desktop")
os.makedirs(os.path.join(desk, "Pictures"), exist_ok=True)
kinds = [("Screenshot %d.png", 9), ("invoice-%d.pdf", 8), ("track %d.mp3", 4), ("notes %d.txt", 5), ("report-%d.docx", 4),
         ("setup-%d.zip", 3), ("thing-%d", 4), ("clip %d.mp4", 3)]
k = 0
for pat, n in kinds:
    for i in range(n):
        p = os.path.join(desk, pat % i)
        open(p, "wb").write(os.urandom(2000 + 997 * k))
        os.utime(p, (now - k * 9 * 86400, now - k * 9 * 86400))
        k += 1

# Documents: a 4-page PDF (by hand) with its info and where it came from, the Word file beside it,
# a copy by name, a Markdown file with front matter, a C++ file, a lease as .docx
import zipfile
docs = os.path.join(home, "Documents")
os.makedirs(docs, exist_ok=True)
def pdf(path, title, pages):
    objs = ["<< /Type /Catalog /Pages 2 0 R >>", None, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>",
            "<< /Title (%s) /Author (Finance team) /Subject (Results and outlook) /Keywords (quarterly, results) /Creator (LibreOffice Writer) /CreationDate (D:20261003164000Z) >>" % title]
    kids = []
    for i, (head, lines) in enumerate(pages):
        ops = "BT /F2 22 Tf 72 760 Td (%s) Tj ET\n" % head
        y = 720
        for l in lines:
            ops += "BT /F1 12 Tf 72 %d Td (%s) Tj ET\n" % (y, l)
            y -= 18
        ops += "0.23 0.36 0.67 rg\n" + "".join("%d 380 40 %d re f\n" % (100 + k * 90, 40 + (k * 37 + i * 23) % 120) for k in range(4))
        objs.append("<< /Length %d >>\nstream\n%sendstream" % (len(ops), ops))
        objs.append("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595.28 841.89] /Contents %d 0 R /Resources << /Font << /F1 3 0 R /F2 4 0 R >> >> >>" % len(objs))
        kids.append(len(objs))
    objs[1] = "<< /Type /Pages /Kids [%s] /Count %d >>" % (" ".join("%d 0 R" % k for k in kids), len(kids))
    out = b"%PDF-1.4\n"
    offs = []
    for i, o in enumerate(objs):
        offs.append(len(out))
        out += ("%d 0 obj\n%s\nendobj\n" % (i + 1, o)).encode("latin-1")
    x = len(out)
    out += ("xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)).encode()
    for o in offs: out += ("%010d 00000 n \n" % o).encode()
    out += ("trailer\n<< /Size %d /Root 1 0 R /Info 5 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)).encode()
    open(path, "wb").write(out)
body = ["Revenue for the quarter rose to 4.8 million, up 12 percent on the second quarter,",
        "as the new support plans reached their first full quarter of sales.",
        "Costs grew more slowly than revenue. Hosting costs fell after the move",
        "to the new region, while hiring added two people to support."]
rpt = os.path.join(docs, "Quarterly report Q3.pdf")
pdf(rpt, "Quarterly report: third quarter", [("Quarterly report: third quarter", body), ("Revenue by plan", body[2:] + body[:2]),
    ("Costs", body), ("Outlook", ["We expect revenue of 5.0 to 5.2 million in the fourth quarter.", "Renewal timing could move some revenue."])])
shutil.copy(rpt, os.path.join(docs, "Quarterly report Q3 (1).pdf"))
try:
    os.setxattr(rpt, "user.xdg.origin.url", b"https://intranet.example.com/reports/q3.pdf")
    os.setxattr(rpt, "user.xdg.tags", b"Work,To read")
    os.setxattr(rpt, "user.xdg.comment", b"Numbers for the board pack")
except OSError as e:
    print("xattr:", e)
def docx(path, title, paras):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", "<Types/>")
        z.writestr("docProps/core.xml", "<cp:coreProperties><dc:title>%s</dc:title><dc:creator>J. Okafor</dc:creator><dc:subject>Flat 4, renewal</dc:subject><cp:keywords>lease, 2027</cp:keywords><cp:lastModifiedBy>A. Bell</cp:lastModifiedBy><dcterms:created>2026-12-02T11:03:00Z</dcterms:created></cp:coreProperties>" % title)
        z.writestr("docProps/app.xml", "<Properties><Pages>2</Pages><Application>Microsoft Office Word</Application></Properties>")
        xml = "".join("<w:p>%s<w:r><w:t>%s</w:t></w:r></w:p>" % ("<w:pPr><w:pStyle w:val=\"%s\"/></w:pPr>" % st if st else "", t) for st, t in paras)
        z.writestr("word/document.xml", "<w:document><w:body>%s</w:body></w:document>" % xml)
docx(os.path.join(docs, "Quarterly report Q3.docx"), "Quarterly report", [("Title", "Quarterly report"), ("", body[0])])
docx(os.path.join(docs, "Lease agreement 2027.docx"), "Residential lease agreement", [
    ("Title", "Residential lease agreement"),
    ("", "This agreement is made on 2 December 2026 between the landlord and the tenant named below, for the flat described in section 2."),
    ("Heading1", "1. Term"), ("", "The lease runs for twelve months from 1 January 2027 and ends on 31 December 2027, unless renewed in writing."),
    ("Heading1", "2. The flat"), ("", "Flat 4, second floor, with one parking space and the use of the shared garden."),
    ("Heading1", "3. Rent"), ("ListParagraph", "The rent is due on the first day of each month by bank transfer."),
    ("", "The deposit is held in a protected scheme and returned within 30 days of the end of the lease.")])
open(os.path.join(docs, "notes.md"), "w").write("""---
title: Stillwater notes
keywords: [notes, setup]
---
# Stillwater notes

Working notes for setting up a new machine with the session,
the plugin and the **Files** app.

## Install

```
./install.sh --stage build/stage
scripts/install-tree.sh build/stage
```

Run `system/install.sh` once for the root services. See [the docs](docs/session.md).

> The plugin reloads itself after each build; the shell restarts
> when its folder holds still for a second.

## Folders

| Folder | Holds |
|---|---|
| plugin/ | The interface layer |
| tools/ | Files, Settings, the lock |

- [x] Document pages in Files
- [ ] Check the notes on a fresh install
1. First
2. Second
""")
code = ["// Thumbnails: one worker, a queue, results posted back to the window.", '#include "thumbnail.hpp"', "#include <mutex>", "",
        "namespace files {", "", "static constexpr int kMaxEdge = 512;", ""]
for i in range(60):
    code += ["void ThumbCache::request%d(const std::string &path, uint64_t mtime) {" % i, "    std::lock_guard lock(mu_);",
             "    if (pending_.count(path)) return;  // already asked for: the worker posts it when it is done, and the window repaints then", "    queue_.push_back({path, mtime});", "}", ""]
code += ["}  // namespace files"]
open(os.path.join(docs, "thumbnail.cpp"), "w").write("\n".join(code) + "\n")
EOP

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-files-folder
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
key() { m testkey \$1 >/dev/null; sleep 0.25; }
chord() { local last=\${@: -1}; local mods=("\${@:1:\$#-1}"); for k in "\${mods[@]}"; do m testkey \$k press >/dev/null; done; sleep 0.1
    m testkey \$last >/dev/null; sleep 0.1; for k in "\${mods[@]}"; do m testkey \$k release >/dev/null; done; sleep 1.0; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
d="\$HOME/Downloads"
mkdir -p "\$d/blender-4.3/bin" "\$d/Wallpapers" "\$HOME/Projects/demo"
head -c 3000000 /dev/zero >"\$d/blender-4.3.tar.xz"
head -c 9000000 /dev/zero >"\$d/blender-4.3/bin/blender"
head -c 400000 /dev/urandom >"\$d/fonts-inter.zip"
head -c 120000 /dev/urandom >"\$d/report.pdf"
cp "\$d/report.pdf" "\$d/report (1).pdf"
head -c 800000 /dev/urandom >"\$d/ubuntu-26.04.iso.part"; touch -d '3 days ago' "\$d/ubuntu-26.04.iso.part"
head -c 2000000 /dev/urandom >"\$d/tax-2024-scans.zip"; touch -a -m -d '200 days ago' "\$d/tax-2024-scans.zip"
head -c 5000000 /dev/urandom >"\$d/conference-talk.mp4"
for i in 1 2 3 4; do head -c \$((i * 150000)) /dev/urandom >"\$d/Wallpapers/dunes-\$i.jpg"; done
head -c 300000 /dev/urandom >"\$d/Screenshot 2026-12-14 09-12-44.png"
echo "notes" >"\$d/notes.md"
# A code project: a git repository with a build, one change and a new file
pj="\$HOME/Projects/demo"
mkdir -p "\$pj/src"
printf 'cmake_minimum_required(VERSION 3.16)\nproject(demo C)\nadd_executable(demo src/main.c)\n' >"\$pj/CMakeLists.txt"
printf '#!/bin/sh\necho building demo\n' >"\$pj/build.sh"; chmod +x "\$pj/build.sh"
printf 'int main(void) { return 0; }\n' >"\$pj/src/main.c"
( cd "\$pj" && git init -q -b main && git add -A && git -c user.name=Demo -c user.email=demo@example.invalid commit -q -m "First light" )
printf 'int main(void) { return 1; }\n' >"\$pj/src/main.c"
echo todo >"\$pj/TODO.md"
python3 "$seed/media.py" "\$HOME" >>\$run/answers.txt 2>&1
sleep 8
{
if [ -n "${FAKE_SOFFICE:-}" ]; then
    # A stand-in LibreOffice: "converts" by copying the report PDF to <outdir>/<stem>.pdf (the page's side of it)
    mkdir -p "\$HOME/.fakebin"
    cat >"\$HOME/.fakebin/soffice" <<'EOF2'
#!/bin/sh
out=; for a in "\$@"; do [ "\$prev" = --outdir ] && out=\$a; prev=\$a; last=\$a; done
sleep 2
stem=\$(basename "\$last"); stem=\${stem%.*}
cp "\$HOME/Documents/Quarterly report Q3.pdf" "\$out/\$stem.pdf"
EOF2
    chmod +x "\$HOME/.fakebin/soffice"
    export PATH="\$HOME/.fakebin:\$PATH"
fi
if [ -n "${FAKE_FLATPAK:-}" ]; then
    # A stand-in flatpak: Flathub is a remote, Tide 2.0.3 is installed; install asks and records, uninstall forgets
    mkdir -p "\$HOME/.fakebin"
    printf 'app/org.example.Tide/x86_64/stable\t2.0.3\tsystem\n' >"\$HOME/.fake-flatpak-list"
    cat >"\$HOME/.fakebin/flatpak" <<'EOF3'
#!/bin/sh
list="\$HOME/.fake-flatpak-list"
case "\$1" in
list) cat "\$list" ;;
remotes) printf 'flathub\thttps://dl.flathub.org/repo/\n' ;;
install)
    echo "Looking for matches…"
    echo "        ID                Branch   Op   Remote    Download"
    echo " 1.     org.gimp.GIMP     stable   i    flathub   < 141.2 MB"
    printf 'Proceed with these changes to the system installation? [Y/n]: '
    read a
    case "\$a" in n*|N*) echo "Changes not made"; exit 1 ;; esac
    sleep 1; echo "Installation complete."
    case "\$*" in *flatpakref*) printf 'app/org.gimp.GIMP/x86_64/stable\t3.0.4\tsystem\n' >>"\$list" ;;
                  *) grep -v Tide "\$list" >"\$list.n"; mv "\$list.n" "\$list"; printf 'app/org.example.Tide/x86_64/stable\t2.1.0\tsystem\n' >>"\$list" ;; esac ;;
uninstall) grep -v "\$(echo "\$2" | cut -d/ -f1)" "\$list" >"\$list.n"; mv "\$list.n" "\$list"; echo "Uninstall complete." ;;
run) exit 0 ;;
esac
EOF3
    chmod +x "\$HOME/.fakebin/flatpak"
    export PATH="\$HOME/.fakebin:\$PATH"
fi
if [ -n "${FAKE_WINETRICKS:-}" ]; then
    # A stand-in winetricks: says what it would do, records the verb in the prefix's winetricks.log
    mkdir -p "\$HOME/.fakebin"
    cat >"\$HOME/.fakebin/winetricks" <<'EOF4'
#!/bin/sh
echo "Executing w_do_call \$1 (prefix \$WINEPREFIX)"
sleep 1
mkdir -p "\$WINEPREFIX" && echo "\$1" >>"\$WINEPREFIX/winetricks.log"
echo "\$1 installed"
EOF4
    chmod +x "\$HOME/.fakebin/winetricks"
    export PATH="\$HOME/.fakebin:\$PATH"
fi
echo "--- Files with ~/${PAGE:-Downloads} selected; Shift+F10: its page"
MYSHELL_MPV_LOG=\$run/mpv.log MYSHELL_MPV_AO=null "$files" --select "\$HOME/${PAGE:-Downloads}" >>\$run/files.log 2>&1 &
sleep 6
read -r wx wy ww wh < <(win stillwater-files-neo)
echo "files window: \$wx \$wy \$ww \$wh"
chord 42 68
sleep 2
} >>\$run/answers.txt 2>&1
shot 01-page
{ key 109; } >>\$run/answers.txt 2>&1
shot 02-page-down
{ key 107; } >>\$run/answers.txt 2>&1
shot 03-end
{ key 102; } >>\$run/answers.txt 2>&1
for c in ${CLICKS:-}; do
    {
    if [ "\${c#k:}" != "\$c" ]; then
        # k:CODE.CODE...,name: evdev key codes typed in order (S for Shift held over the next one)
        IFS=, read -r codes name <<<"\${c#k:}"
        echo "--- keys \$name: \$codes"
        shift_next=0
        for k in \${codes//./ }; do
            if [ "\$k" = S ]; then shift_next=1; continue; fi
            if [ \$shift_next = 1 ]; then m testkey 42 press >/dev/null; m testkey \$k >/dev/null; m testkey 42 release >/dev/null; shift_next=0
            else m testkey \$k >/dev/null; fi
            sleep 0.08
        done
        sleep 1
    else
        IFS=, read -r cx cy name <<<"\$c"
        echo "--- click \$name at \$cx,\$cy (window-relative)"
        click \$((wx + cx)) \$((wy + cy))
    fi
    } >>\$run/answers.txt 2>&1
    shot "click-\${c##*,}"
done
{
echo "--- what's left in Downloads"
ls -1 "\$d"
if [ -f "\$HOME/${PAGE:-Downloads}" ]; then
    echo "--- the page's file: its user attributes"
    python3 -c 'import os,sys
for n in os.listxattr(sys.argv[1]): print(n, "=", os.getxattr(sys.argv[1], n).decode(errors="replace"))' "\$HOME/${PAGE:-Downloads}"
    case "${PAGE:-}" in *.md|*.txt) echo "--- its first lines"; head -6 "\$HOME/${PAGE:-Downloads}" ;; esac
fi
echo "--- warnings"
grep -a -i -E "error|warn|abort|segv" \$run/files.log | tail -5
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-files-folder
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-files-folder/shots \
    "$root/scripts/headless-shell.sh" -t ${SECONDS_RUN:-100} -s true -p "$plugin" -n files-folder -C "$seed/cfg" -- "mkdir -p /tmp/msc-files-folder/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-files-folder/answers.txt"
cat /tmp/msc-files-folder/answers.txt 2>/dev/null
