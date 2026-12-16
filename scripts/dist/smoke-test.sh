#!/usr/bin/env bash
# Installs a release tarball in clean containers of the distributions we target and starts the
# session in each, as a person would get it (podman). Per distribution:
#   1. the packages scripts/dist/runtime-packages.txt names for it (required ones only), nothing else;
#   2. the tarball's ./install.sh, as root: it must find no library missing;
#   3. every ELF file resolves all its libraries (ldd);
#   4. with a GPU render node (/dev/dri/renderD*): the installed session (stillwater-session,
#      STILLWATER_CORE_BACKEND=headless) as an ordinary account: the plugin loads, the core and
#      the supervised components are still running after the start, nothing failed to load or
#      crashed in the session log, and a screenshot is saved. Without one (hosted CI runners)
#      only stillwater-core --help runs.
#
#   scripts/dist/smoke-test.sh [-k] [-o DIR] TARBALL [IMAGE...]
#     IMAGE   default: debian 12 and 13, ubuntu 24.04, fedora 43 and 45, archlinux (full names below)
#     -o DIR  where each run's files go (default build/dist/smoke): DIR/<image>/{result.txt,
#             install.log, session.log, screen.png, ...}
#     -k      keep the containers (podman ps -a; remove them yourself)
#
# Exit status: the number of distributions that failed.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
out=$root/build/dist/smoke keep=""
while getopts "ko:" o; do
    case $o in
        k) keep=1 ;;
        o) out=$OPTARG ;;
        *) sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//p}' "$0"; exit 2 ;;
    esac
done
shift $((OPTIND - 1))
tarball=$(readlink -f "${1:?usage: $0 [-k] [-o DIR] TARBALL [IMAGE...]}")
shift
images=("$@")
((${#images[@]})) || images=(docker.io/library/debian:12 docker.io/library/debian:13 docker.io/library/ubuntu:24.04 registry.fedoraproject.org/fedora:43 registry.fedoraproject.org/fedora:45 docker.io/library/archlinux:latest)

gpu=()
# The session's account in the container (uid 4321) is the person running this, so it may open the
# render node where only they can (Ubuntu: 0660 and an ACL; Fedora: 0666).
ls /dev/dri/renderD* >/dev/null 2>&1 && gpu=(--device /dev/dri --userns=keep-id:uid=4321,gid=4321 --user 0:0)

# What runs inside each container, as root.
inside=$(mktemp)
trap 'rm -f "$inside"' EXIT
cat >"$inside" <<'EOS'
#!/bin/bash
set -uo pipefail
out=/out
fail() { echo "FAIL: $*" | tee -a "$out/result.txt"; }
. /etc/os-release
echo "$PRETTY_NAME" >"$out/result.txt"

# ---- 1. the packages ----
pk=/pkg/runtime-packages.txt
req=""
for id in $ID ${ID_LIKE:-}; do
    req=$(awk -v id="$id" '!/^#/ && $2 == "required" { n = split($1, a, ","); for (i = 1; i <= n; i++) if (a[i] == id) { $1 = $2 = ""; print; exit } }' "$pk" | xargs)
    [[ -n $req ]] && break
done
[[ -n $req ]] || { fail "no packages listed for $ID"; exit 1; }
tools="xz tar findutils procps util-linux"   # the test's own: unpack, pgrep, runuser
{
    case $ID in
        debian | ubuntu)
            export DEBIAN_FRONTEND=noninteractive
            apt-get update -q && apt-get install -y -q --no-install-recommends $req xz-utils procps ;;
        fedora) dnf -y -q install --setopt=install_weak_deps=False $req $tools ;;
        arch) pacman -Syu --noconfirm --needed $req xz procps-ng util-linux ;;
    esac
} >"$out/packages.log" 2>&1 || { fail "package install (packages.log)"; tail -5 "$out/packages.log"; exit 1; }

# ---- 2. the install ----
mkdir -p /root/rel && tar -xJf /pkg/release.tar.xz -C /root/rel
cd /root/rel/stillwater-* || { fail "the tarball has no stillwater-*/ folder"; exit 1; }
./install.sh >"$out/install.log" 2>&1 || fail "install.sh exited $? (install.log)"
grep -A2 "^==> Missing libraries" "$out/install.log" && fail "install.sh: libraries missing"

# ---- 3. every ELF file resolves its libraries ----
# The core's files only (manifest "core"): the root services' extra libraries are recommended
# packages, not installed here. A library's own folder counts (Skia's and FFmpeg's siblings).
while IFS= read -r f; do
    [[ -f $f && $(head -c4 "$f" 2>/dev/null) == $'\x7fELF' ]] || continue
    nf=$(LD_LIBRARY_PATH=$(dirname "$f") ldd "$f" 2>/dev/null | grep "not found" | awk '{print $1}' | tr '\n' ' ')
    [[ -n $nf ]] && fail "ldd ${f#/usr/local/}: $nf"
done </usr/local/share/stillwater-core/manifest.d/core
/usr/local/bin/stillwater-core --help >/dev/null 2>&1 || fail "stillwater-core --help exited $?"

# ---- 4. the session, headless, as a person ----
if ! ls /dev/dri/renderD* >/dev/null 2>&1; then
    echo "no render node: the session isn't started" >>"$out/result.txt"
else
    # podman may have put uid 4321 in /etc/passwd already, under the host account's name
    sed -i '/^[^:]*:[^:]*:4321:/d' /etc/passwd /etc/group /etc/shadow
    groupadd -g 4321 person && useradd -m -u 4321 -g 4321 -s /bin/bash person || fail "useradd"
    install -d -m 700 -o person -g person /tmp/xdg /tmp/shots
    chmod 777 "$out"
    runuser -u person -- env -i HOME=/home/person USER=person LOGNAME=person PATH=/usr/local/bin:/usr/bin:/bin \
        XDG_RUNTIME_DIR=/tmp/xdg STILLWATER_CORE_BACKEND=headless MYSHELL_CORE_HEADLESS_SHOTS=/tmp/shots \
        RUST_LOG=info,smithay=warn \
        setsid timeout 120 /usr/local/bin/stillwater-session </dev/null >/dev/null 2>&1 &
    as_person() { runuser -u person -- env XDG_RUNTIME_DIR=/tmp/xdg "$@"; }
    # Up when the plugin says it's loaded (slow machines: up to 60 s), then 15 s for the components.
    status="" sock=""
    for _ in $(seq 60); do
        sleep 1
        sock=$(cd /tmp/xdg 2>/dev/null && ls wayland-* 2>/dev/null | grep -v '\.lock$' | head -n1)
        [[ -n $sock ]] || continue
        status=$(as_person WAYLAND_DISPLAY="$sock" timeout 3 /usr/local/bin/stillwater-core msg plugin status 2>&1) || true
        [[ $status == *"loaded: true"* ]] && break
    done
    echo "$status" >"$out/plugin-status.txt"
    [[ $status == *"loaded: true"* ]] || fail "the plugin isn't loaded (plugin-status.txt)"
    sleep 15
    touch /tmp/shots/shot
    sleep 3
    cp /tmp/shots/*.png "$out/" 2>/dev/null || fail "no screenshot"
    ps -u person -o pid=,etimes=,args= >"$out/processes.txt"
    pgrep -u person -x stillwater-core >/dev/null || fail "the core isn't running"
    for comp in stillwater-settingsd stillwater-files-neo; do
        pgrep -u person -f "$comp" >/dev/null || fail "$comp isn't running (processes.txt)"
    done
    as_person WAYLAND_DISPLAY="$sock" timeout 3 /usr/local/bin/stillwater-core msg plugin layers >"$out/layers.txt" 2>&1 || true
    pkill -u person -x stillwater-core
    sleep 2
    cp /home/person/.local/state/stillwater-core/session.log* "$out/" 2>/dev/null
    for pat in "error while loading shared libraries" "panicked at" "Segmentation fault" "core dumped" "undefined symbol"; do
        grep -F "$pat" "$out"/session.log* 2>/dev/null | head -3 | sed "s/^/session.log: /" | while read -r l; do fail "$l"; done
    done
fi
grep -q '^FAIL' "$out/result.txt" && exit 1
echo PASS >>"$out/result.txt"
EOS
chmod 755 "$inside"

failed=0
for img in "${images[@]}"; do
    tag=${img##*/}; tag=${tag//:/-}
    dir=$out/$tag
    rm -rf "$dir" && mkdir -p "$dir"
    echo "==> $img"
    name=sw-smoke-$tag-$$
    if [[ -n $keep ]]; then life=(--name "$name"); else life=(--rm); fi
    podman run "${life[@]}" --security-opt label=disable "${gpu[@]}" \
        -v "$tarball:/pkg/release.tar.xz:ro" -v "$root/scripts/dist/runtime-packages.txt:/pkg/runtime-packages.txt:ro" \
        -v "$inside:/inside.sh:ro" -v "$dir:/out" \
        "$img" /inside.sh >"$dir/run.log" 2>&1 || true
    if grep -q '^PASS' "$dir/result.txt" 2>/dev/null; then
        echo "    PASS ($(head -n1 "$dir/result.txt"))"
    else
        failed=$((failed + 1))
        sed 's/^/    /' "$dir/result.txt" 2>/dev/null || echo "    no result: see $dir/run.log"
    fi
done
echo
echo "$((${#images[@]} - failed)) of ${#images[@]} passed; files in $out"
exit "$failed"
