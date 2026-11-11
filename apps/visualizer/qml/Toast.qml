import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A short notice over the viewport (12 §6.3): a screenshot written, with Open and Show in folder, or one that failed.
// It hides itself after a few seconds, longer for a failure; a newer notice replaces it.
Rectangle {
    id: toast

    property string message
    property string path // the written file; empty for a failure
    property bool failed: false

    signal openRequested(string path)
    signal showInFolderRequested(string path)

    function show(message, path, failed) {
        toast.message = message
        toast.path = path
        toast.failed = failed
        toast.visible = true
        hide_timer.interval = failed ? 10000 : 6000
        hide_timer.restart()
    }

    visible: false
    radius: 4
    color: toast.failed ? Qt.rgba(0.55, 0.12, 0.12, 0.92) : Qt.rgba(0.1, 0.1, 0.1, 0.88)
    implicitWidth: row.implicitWidth + 16
    implicitHeight: row.implicitHeight + 10

    // A link-like action, readable on the dark band
    component ToastAction: Label {
        id: action

        signal activated()

        color: action_hover.hovered ? "white" : "#9fd0ff"
        font.underline: action_hover.hovered
        padding: 2

        HoverHandler {
            id: action_hover
            cursorShape: Qt.PointingHandCursor
        }

        TapHandler {
            onTapped: action.activated()
        }
    }

    Timer {
        id: hide_timer
        onTriggered: toast.visible = false
    }

    // Kept on screen while the pointer is over it
    HoverHandler {
        onHoveredChanged: hovered ? hide_timer.stop() : hide_timer.restart()
    }

    RowLayout {
        id: row

        anchors.centerIn: parent
        spacing: 8

        Label {
            Layout.maximumWidth: 520
            text: toast.message
            color: "white"
            elide: Text.ElideMiddle
            textFormat: Text.PlainText
        }

        ToastAction {
            visible: toast.path !== ""
            text: "Open"
            onActivated: toast.openRequested(toast.path)
        }

        ToastAction {
            visible: toast.path !== ""
            text: "Show in folder"
            onActivated: toast.showInFolderRequested(toast.path)
        }

        ToastAction {
            text: "✕"
            onActivated: toast.visible = false
        }
    }
}
