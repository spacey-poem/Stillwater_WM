#!/usr/bin/env bash
# End-to-end headless test of language packs (.swlang), runtime XKB keymap switching,
# WASM IME discovery, myshell-wm.sock commands, and external (Fcitx5/IBus) handoff.
#
#   scripts/probe/plugin_lang.sh [PLUGIN.so]
#
# Uses scripts/headless-shell.sh (never touches the live session) and leaves logs in
# /tmp/msc-plugin-lang/.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg_bin="$root/build/libs/plugins/stillwater-pkg"
en_swlang="$root/build/plugin-pkg/EnglishUS.swlang"
fr_swlang="$root/sdk/examples/lang-starter/out/FrenchStarter.swlang"
ime_swlang="$root/sdk/examples/ime-starter/out/StarterPhoneticIME.swlang"
ac_bin="$root/build/tools/autocorrect/myshell-autocorrect"
core_bin="$root/target/release/stillwater-core"

for f in "$plugin" "$pkg_bin" "$en_swlang" "$fr_swlang" "$ime_swlang" "$ac_bin" "$core_bin"; do
    if [ ! -e "$f" ]; then
        echo "missing prerequisite: $f" >&2
        exit 1
    fi
done

run="/tmp/msc-plugin-lang"
rm -rf "$run"
mkdir -p "$run"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
# Where the English pack came with the system (./install.sh has been run here), an image can't take its name.
en_answer="/Languages/English (US).swlang"
for d in /usr/share /usr/local/share; do
    [ ! -e "$d/stillwater/plugins/dev.stillwater.lang.en-us/manifest.json" ] || en_answer="came with the system"
done

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run="$run"
fail=0
log() { echo "\$*" >>"\$run/answers.txt"; }
check_has() {
    local label="\$1" hay="\$2" needle="\$3"
    if [[ "\$hay" != *"\$needle"* ]]; then
        log "FAIL [\$label]: missing '\$needle' in: \$hay"
        fail=\$((fail + 1))
    else
        log "PASS [\$label]"
    fi
}

sleep 2
"\$MSC_BIN" msg plugin skiabar on >/dev/null 2>&1 || true
sleep 0.2

out="\$("\$MSC_BIN" msg plugin lang status 2>&1)"
log "\$ msg plugin lang status -> \$out"
check_has "initial-status" "\$out" "active=default"
check_has "initial-ime" "\$out" "ime=stillwater"

# Install both .swlang archives into the isolated HOME (~/Languages) via stillwater-pkg.
out="\$("$pkg_bin" install "$en_swlang" 2>&1)"
log "\$ stillwater-pkg install EnglishUS.swlang -> \$out"
check_has "install-en" "\$out" "$en_answer"

out="\$("$pkg_bin" install "$ime_swlang" 2>&1)"
log "\$ stillwater-pkg install StarterPhoneticIME.swlang -> \$out"
check_has "install-ime" "\$out" "/Languages/Starter Phonetic IME.swlang"

out="\$("$pkg_bin" install "$fr_swlang" 2>&1)"
log "\$ stillwater-pkg install FrenchStarter.swlang -> \$out"
check_has "install-fr" "\$out" "/Languages/French Starter Pack.swlang"

out="\$("\$MSC_BIN" msg plugin pkg list 2>&1)"
log "\$ msg plugin pkg list -> \$out"
check_has "pkg-list-en" "\$out" "dev.stillwater.lang.en-us"
check_has "pkg-list-fr" "\$out" "org.example.lang.starter"
check_has "pkg-list-ime" "\$out" "org.example.lang.ime-starter"

out="\$("\$MSC_BIN" msg plugin pkg enable dev.stillwater.lang.en-us 2>&1)"
log "\$ enable en -> \$out"
out="\$("\$MSC_BIN" msg plugin pkg enable org.example.lang.starter 2>&1)"
log "\$ enable fr -> \$out"
out="\$("\$MSC_BIN" msg plugin pkg enable org.example.lang.ime-starter 2>&1)"
log "\$ enable ime -> \$out"

out="\$("\$MSC_BIN" msg plugin lang list 2>&1)"
log "\$ msg plugin lang list -> \$out"
check_has "lang-list-default" "\$out" "default"
check_has "lang-list-en" "\$out" "dev.stillwater.lang.en-us/us-qwerty"
check_has "lang-list-ime" "\$out" "org.example.lang.ime-starter/starter-romaji"

# Switch active input source via msg plugin lang use + next (exercises host.setKeymap).
out="\$("\$MSC_BIN" msg plugin lang use dev.stillwater.lang.en-us/us-qwerty 2>&1)"
log "\$ lang use en-us -> \$out"
check_has "use-en" "\$out" "active=dev.stillwater.lang.en-us/us-qwerty"

bar_tgt=""
for _t in 1 2 3 4 5; do
    sleep 0.2
    bar_tgt="\$("\$MSC_BIN" msg plugin skiabar target status:lang 2>&1 || true)"
    [[ "\$bar_tgt" != no* ]] && [[ "\$bar_tgt" == *" "* ]] && break
done
log "\$ skiabar target status:lang -> \$bar_tgt"
if [[ "\$bar_tgt" != no* ]] && [[ "\$bar_tgt" == *" "* ]]; then
    read -r bx by bw bh <<<"\$bar_tgt"
    cx=\$((bx + bw / 2)); cy=\$((by + bh / 2))
    "\$MSC_BIN" msg pointer "\$cx" "\$cy"; sleep 0.4
    "\$MSC_BIN" msg pointer "\$cx" "\$cy" press; sleep 0.1
    "\$MSC_BIN" msg pointer "\$cx" "\$cy" release; sleep 0.5
    out_after="\$("\$MSC_BIN" msg plugin lang status 2>&1)"
    log "\$ lang status after bar click -> \$out_after"
    check_has "bar-click-cycled" "\$out_after" "active=default"
else
    log "FAIL [bar-target-lang]: missing status:lang target (\$bar_tgt)"
    fail=\$((fail + 1))
fi

out="\$("\$MSC_BIN" msg plugin lang use org.example.lang.ime-starter/starter-romaji 2>&1)"
log "\$ lang use starter-romaji -> \$out"
check_has "use-ime" "\$out" "active=org.example.lang.ime-starter/starter-romaji"

out="\$("\$MSC_BIN" msg plugin lang next 2>&1)"
log "\$ lang next -> \$out"
check_has "lang-next" "\$out" "active=default"

# Switch UI display language live via msg plugin lang ui, check localized palette row, and revert.
out="\$("\$MSC_BIN" msg plugin lang ui org.example.lang.starter/fr_FR 2>&1)"
log "\$ lang ui fr_FR -> \$out"
check_has "lang-ui-fr" "\$out" "locale=fr_FR"
"\$MSC_BIN" msg plugin palette open >/dev/null 2>&1 || true
"\$MSC_BIN" msg plugin palette type "Source de saisie" >/dev/null 2>&1 || true
pal_rows="\$("\$MSC_BIN" msg plugin palette rows 2>&1 || true)"
log "\$ palette rows (fr_FR) -> \$pal_rows"
check_has "palette-localized" "\$pal_rows" "Source de saisie"
"\$MSC_BIN" msg plugin palette close >/dev/null 2>&1 || true

out="\$("\$MSC_BIN" msg plugin lang ui default 2>&1)"
log "\$ lang ui default -> \$out"
check_has "lang-ui-default" "\$out" "ui=default"

# Switch IME mode to external (Fcitx5/IBus) and verify myshell-autocorrect exits cleanly.
out="\$("\$MSC_BIN" msg plugin lang ime external 2>&1)"
log "\$ lang ime external -> \$out"
check_has "ime-external" "\$out" "ime=external"

sleep 1  # (the one that ran is being stopped: not the one started here)
timeout 4 "$ac_bin" >"\$run/autocorrect-external.log" 2>&1
ac_rc=\$?
log "\$ myshell-autocorrect (external mode) rc=\$ac_rc"
if [ "\$ac_rc" -ne 0 ]; then
    log "FAIL [autocorrect-external-exit]: rc=\$ac_rc"
    fail=\$((fail + 1))
else
    log "PASS [autocorrect-external-exit]"
fi

out="\$("\$MSC_BIN" msg plugin lang ime stillwater 2>&1)"
log "\$ lang ime stillwater -> \$out"
check_has "ime-stillwater" "\$out" "ime=stillwater"

# Exercise myshell-wm.sock language commands.
sock_out="\$(python3 - <<'PY'
import os, socket
sock_path = os.path.join(os.environ["XDG_RUNTIME_DIR"], "myshell-wm.sock")
def ask(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock_path)
    s.sendall((cmd + "\n").encode())
    s.settimeout(2.0)
    data = b""
    while b"\n" not in data:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
    s.close()
    return data.decode(errors="replace").strip()

for cmd in [
    "GET_LANGUAGES",
    "SET_INPUT_SOURCE org.example.lang.ime-starter/starter-romaji",
    "NEXT_INPUT_SOURCE",
    "SET_UI_LANGUAGE org.example.lang.starter/fr_FR",
    "SET_UI_LANGUAGE default",
    "SET_IME_MODE external",
    "SET_IME_MODE stillwater",
]:
    print(f"{cmd} => {ask(cmd)}")
PY
)"
log "\$ socket -> \$sock_out"
check_has "sock-get" "\$sock_out" "EVENT:LANGUAGES "
check_has "sock-set" "\$sock_out" "EVENT:INPUT_SOURCE org.example.lang.ime-starter/starter-romaji"
check_has "sock-next" "\$sock_out" "EVENT:INPUT_SOURCE default"
check_has "sock-ui-fr" "\$sock_out" "EVENT:UI_LANGUAGE org.example.lang.starter/fr_FR"
check_has "sock-ui-def" "\$sock_out" "EVENT:UI_LANGUAGE default"
check_has "sock-mode-ext" "\$sock_out" "EVENT:IME_MODE external"
check_has "sock-mode-sw" "\$sock_out" "EVENT:IME_MODE stillwater"

echo "\$fail" >"\$run/fail_count"
EOS
chmod +x "$seed/drive.sh"

"$root/scripts/headless-shell.sh" -t 25 -s true -p "$plugin" -n plugin-lang -- "bash $seed/drive.sh" || true

if [ ! -f "$run/fail_count" ]; then
    echo "plugin_lang: harness did not complete (no $run/fail_count); check $run/extra.log and $run/core.log" >&2
    exit 1
fi
cat "$run/answers.txt"
fail="$(cat "$run/fail_count")"
if [ "$fail" -ne 0 ]; then
    echo "plugin_lang: $fail check(s) failed" >&2
    exit 1
fi
echo "plugin_lang: all checks passed"
