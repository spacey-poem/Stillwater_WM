# Browser Tab Sync

A Chrome/Chromium window's tabs in the dock menu (`libs/shell_ui/shell_ui/bar/dock_menu.cpp`) and the command
palette's "Chrome Tabs" group (`plugin/stillwater/ipc/palette_native.cpp`). The tab state and the
window matching are `libs/services/services/browser_tabs.*`; the interface layer listens on
`$XDG_RUNTIME_DIR/myshell-browser-tabs.sock`.

- `extension/`: the MV3 extension. Its `key` fixes its id at `mopkicecdigdpahpobobbleknhflbfdl`
  wherever it is loaded from.
- `bridge.cpp`: `stillwater-chrome-tabs-bridge`, the native messaging host Chrome starts
  (stdio frames <-> socket lines).
- `org.myshell.chrometabs.json`: the host manifest. `install.sh` writes it to
  `/etc/opt/chrome/native-messaging-hosts/` and `/etc/chromium/native-messaging-hosts/`.
  `allowed_origins` also lists `mefpfajncfeljecooaimgkampcmkglhf`: the id of the copy loaded
  unpacked from the MyShell repo's `tools/chrome-tabs/extension` (an unpacked extension without
  a key is named after its path).

Setup: `./install.sh`, then in `chrome://extensions` (Developer mode) "Load unpacked" from
`$PREFIX/share/stillwater/chrome-tabs-extension`, in each profile that should show its tabs.
Restart Chrome, or reload the extension, after installing the host.
