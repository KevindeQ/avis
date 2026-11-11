import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The non-modal banner over the viewport (12 §7): an error the Visualizer goes on after, with its actions. Part B's
// lockstep failures show one (Retry step, Reload plug-ins, Stop; 12.19). It stays until an action or ✕ closes it, or
// a newer banner replaces it. `errors` is VisualizerDriver.errors (ui::error_reporter).
Rectangle {
    id: banner

    required property QtObject errors

    visible: banner.errors.bannerShown
    color: Qt.rgba(0.45, 0.30, 0.05, 0.94)
    border.color: Qt.rgba(1.0, 0.75, 0.3, 0.6)
    radius: 4
    implicitHeight: row.implicitHeight + 12

    Accessible.role: Accessible.AlertMessage
    Accessible.name: banner.errors.bannerMessage

    RowLayout {
        id: row

        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 6
        spacing: 8

        Label {
            text: "⚠"
            color: "#ffd27f"
            font.pixelSize: 16
        }

        Label {
            Layout.fillWidth: true
            text: banner.errors.bannerMessage
            color: "white"
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        Repeater {
            model: banner.errors.bannerActions

            delegate: Button {
                required property var modelData

                text: modelData.text
                flat: true
                palette.buttonText: "white"
                onClicked: banner.errors.triggerBannerAction(modelData.id)
            }
        }

        ToolButton {
            text: "✕"
            palette.buttonText: "white"
            Accessible.name: "Close"
            onClicked: banner.errors.dismissBanner()
        }
    }
}
