#!/usr/bin/env python3
"""The licence texts a prebuilt release has to carry (THIRD_PARTY.md), into one folder.

    scripts/dist/collect-licenses.py OUT [--skia-src DIR]

OUT/LICENSE, THIRD_PARTY.md, LICENSES/   this project's own files
OUT/vendor/, icons/, fonts/              what the repository bundles
OUT/rust/<crate>-<version>/              each Rust crate's licence files, from cargo's sources
OUT/rust/INDEX.txt                       every crate, its licence and where it comes from
OUT/skia/                                Skia's and those of what is compiled into it (--skia-src)
OUT/ffmpeg/                              the build script: the exact source, its checksum, the options

A crate that ships no licence file is listed with its declared licence and its authors. Fails
when a crate declares none, or one this project can't ship beside (GPL and the like).
"""
import argparse
import json
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
NAMES = re.compile(r"^(licen[cs]e|copying|copyright|notice|unlicense)", re.I)
# The workspace, and the packages whose compiled .wasm is in the release.
MANIFESTS = [("Cargo.toml", "x86_64-unknown-linux-gnu")] + [
    (str(p.relative_to(ROOT)), "wasm32-unknown-unknown")
    for p in sorted(ROOT.glob("packages/*/*/Cargo.toml"))]
SKIA = {
    "skia": "LICENSE",
    "skcms": "modules/skcms/LICENSE",
    "expat": "third_party/externals/expat/expat/COPYING",
    "wuffs": "third_party/externals/wuffs/LICENSE",
    "icu": "third_party/externals/icu/LICENSE",
    "libjpeg-turbo": "third_party/externals/libjpeg-turbo/LICENSE.md",
}


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)


def packages():
    seen = {}
    for manifest, target in MANIFESTS:
        out = subprocess.run(["cargo", "metadata", "--format-version", "1", "--filter-platform", target, "--manifest-path", manifest],
                             cwd=ROOT, stdout=subprocess.PIPE, check=True).stdout
        for p in json.loads(out)["packages"]:
            if p["source"]:
                seen[(p["name"], p["version"])] = p
    return [seen[k] for k in sorted(seen)]


def acceptable(expr):
    # One permissive choice is enough: "MIT OR LGPL-2.1" is fine, "GPL-3.0" alone isn't.
    return any(not re.search(r"\b[AL]?GPL", part) for part in re.split(r"\s+OR\s+|/", expr))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", type=pathlib.Path)
    ap.add_argument("--skia-src", type=pathlib.Path)
    a = ap.parse_args()
    shutil.rmtree(a.out, ignore_errors=True)
    a.out.mkdir(parents=True)
    problems = []

    for f in ("LICENSE", "THIRD_PARTY.md"):
        copy(ROOT / f, a.out / f)
    shutil.copytree(ROOT / "LICENSES", a.out / "LICENSES")
    copy(ROOT / "vendor/smithay/LICENSE.txt", a.out / "vendor/smithay/LICENSE.txt")
    copy(ROOT / "vendor/wayland-backend/LICENSE.txt", a.out / "vendor/wayland-backend/LICENSE.txt")
    copy(ROOT / "vendor/libvterm/LICENSE", a.out / "vendor/libvterm/LICENSE")
    copy(ROOT / "data/fonts/MaterialSymbols-LICENSE", a.out / "fonts/MaterialSymbols-LICENSE")
    copy(ROOT / "scripts/dist/ffmpeg-build.sh", a.out / "ffmpeg/ffmpeg-build.sh")

    index, bare = [], 0
    for p in packages():
        ident = "%s-%s" % (p["name"], p["version"])
        src = pathlib.Path(p["manifest_path"]).parent
        files = [f for f in sorted(src.iterdir()) if f.is_file() and NAMES.match(f.name)]
        if p["license_file"] and (src / p["license_file"]).is_file() and (src / p["license_file"]) not in files:
            files.append(src / p["license_file"])
        for f in files:
            copy(f, a.out / "rust" / ident / f.name)
        lic = p["license"] or ""
        if not lic and not files:
            problems.append(ident + " declares no licence")
        if lic and not acceptable(lic):
            problems.append("%s is %s" % (ident, lic))
        note = ""
        if not files:
            bare += 1
            note = "  [no licence file in the crate; authors: %s]" % (", ".join(p["authors"]) or "see its repository")
        index.append("%s  %s  %s%s" % (ident, lic or "see its licence file", p["repository"] or "https://crates.io/crates/" + p["name"], note))
    (a.out / "rust").mkdir(exist_ok=True)
    (a.out / "rust/INDEX.txt").write_text("\n".join(index) + "\n")

    if a.skia_src:
        for name, rel in SKIA.items():
            f = a.skia_src / rel
            if f.is_file():
                copy(f, a.out / "skia" / (name + "-LICENSE"))
            else:
                problems.append("no %s licence at %s" % (name, f))

    print("licences: %d Rust crates (%d without a licence file of their own) in %s" % (len(index), bare, a.out))
    for p in problems:
        print("error: " + p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
