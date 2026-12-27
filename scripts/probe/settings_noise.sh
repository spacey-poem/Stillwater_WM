#!/bin/bash
# Looks for undrawn areas in the Settings window (black, stripes, noise: only the changed rectangles drawn right).
# Opens Settings > Plugins, clicks the first switch, takes a picture; RUNS times (3) in one headless session.
#
# MYSHELL_KIT_PARTIAL=0 (whole redraws) is the picture to compare with. The cause was the first buffer's size: libs/ui/ui/kit/egl_back.hpp.
#   [RUNS=3] scripts/probe/settings_noise.sh [<settings program>]      default: the build tree's; pictures in /tmp/msc-settings-noise
#
# Every picture has to be clean.
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
app=$(readlink -f "${1:-$here/build/tools/settings/stillwater-settings}")
runs=${RUNS:-3}
name=settings-noise
inner=$(mktemp /tmp/settings-noise.XXXXXX)
trap 'rm -f "$inner"' EXIT
cat >"$inner" <<IN
#!/bin/bash
m() { "\$MSC_BIN" msg "\$@" >/dev/null; }
sleep 4
for i in \$(seq $runs); do
    "$app" --page plugins >/tmp/msc-$name/settings-\$i.log 2>&1 & p=\$!
    sleep 4
    grim /tmp/msc-$name/run-\$i-opened.png
    m pointer 1069 145; sleep .1; m pointer 1069 145 press; sleep .05; m pointer 1069 145 release
    sleep 1.5
    grim /tmp/msc-$name/run-\$i-clicked.png
    kill \$p; sleep 1
done
echo finished
IN
chmod +x "$inner"
"$here/scripts/headless-shell.sh" -s true -n $name -t $((20 + runs * 8)) -p "$here/build/plugin/stillwater/libstillwater-interface.so" -- "$inner"
ls -la /tmp/msc-$name/run-*.png
