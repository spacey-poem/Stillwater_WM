// A plain Qt window for the decoration checks: Qt's Wayland platform asks
// xdg-decoration for server-side decorations when the compositor offers it.
import QtQuick
import QtQuick.Window

Window {
    visible: true
    width: 500
    height: 320
    title: "ssd probe"
    color: "#e8eef8"
    Text { anchors.centerIn: parent; text: "content"; font.pixelSize: 28 }
}
