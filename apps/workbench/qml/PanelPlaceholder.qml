import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A panel whose content comes with a later task: its title and a line saying so
Pane {
    id: panel

    property string title
    property string text
    // Extra lines, for example the selection the panel will show
    property string detail

    padding: 8

    ColumnLayout {
        anchors.fill: parent
        spacing: 6

        Label {
            text: panel.title
            font.bold: true
            visible: panel.title !== ""
        }

        Label {
            Layout.fillWidth: true
            text: panel.text
            wrapMode: Text.WordWrap
            opacity: 0.7
        }

        Label {
            Layout.fillWidth: true
            text: panel.detail
            wrapMode: Text.WordWrap
            visible: panel.detail !== ""
        }

        Item {
            Layout.fillHeight: true
        }
    }
}
