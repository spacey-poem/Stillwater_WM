#pragma once
// `myshell-files-neo --service`: the session's file manager and file picker, windowless and
// resident (the smithay session's supervisor keeps it running, see data/myshell-core-session;
// D-Bus starts it when the portal asks first, and the session's copy then takes over). On the session bus it answers:
//
//   org.freedesktop.FileManager1 (/org/freedesktop/FileManager1): ShowFolders, ShowItems,
//     ShowItemProperties: "Show in folder" from browsers, the shell, downloads. Each opens a
//     window (a process of its own: myshell-files-neo <folder>, or --select <items>).
//   org.freedesktop.impl.portal.FileChooser, as org.freedesktop.impl.portal.desktop.filesneo
//     (/org/freedesktop/portal/desktop): xdg-desktop-portal's open and save dialogs, routed
//     here by myshellcore-portals.conf. Each dialog is `myshell-files-neo --pick 3`
//     (picker.hpp); its answer goes back to the portal, and the app's Close takes it away.
//
// Both names are asked for replacing and replaceable: the newest service answers, and one it
// replaced leaves once its open dialogs are done. FileManager1 is also queued: a holder that
// doesn't allow replacement (the original Files) keeps it until it lets go.
namespace files {

constexpr const char *kPortalBusName = "org.freedesktop.impl.portal.desktop.filesneo";

int runService(bool debug);

}  // namespace files
