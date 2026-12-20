#!/usr/bin/bash
#
# The plugin compiler (docs/plugins.md, "Compiled plugins"): apps' WebAssembly compiled ahead of
# time by an account of its own (stillwater-wasm) into /var/cache/stillwater-wasm, so that they
# start without compiling. Socket-activated, one sandboxed process per request, nothing running
# otherwise. It uses the runtime ./install.sh puts in $PREFIX/lib/stillwater (libstillwater_wasm.so).
# Without this service everything works; apps compile themselves at each start.
# Part of a release. PREFIX, DESTDIR: system/lib.sh. Test: system/wasm-compiler/test.sh
# To remove: stillwater-system-setup remove wasm-compiler
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_build stillwater-wasm-compiler
sw_root "$@"
sw_put 755 "$SYSTEM_BUILD/stillwater-wasm-compiler" "$LIBEXECDIR/stillwater/stillwater-wasm-compiler"
sw_put 644 "$here/stillwater-wasm.sysusers" "$SYSUSERSDIR/stillwater-wasm.conf"
sw_put 644 "$here/stillwater-wasm-compiler.socket" "$UNITDIR/stillwater-wasm-compiler.socket"
sw_subst 644 "$here/stillwater-wasm-compiler@.service" "$UNITDIR/stillwater-wasm-compiler@.service"
sw_put 644 "$REPO/docs/plugins.md" "$DATADIR/doc/stillwater-core/plugins.md"
sw_done wasm-compiler
