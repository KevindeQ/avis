import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The problems list (04 §2.5): the open run's local, catalogue and parameter diagnostics, and the World's and hosts'
// load diagnostics of the last Start. Clicking one shows its field in the run editor.
Pane {
    id: panel

    readonly property QtObject problems: WorkbenchRoot.problems

    // A problem was clicked: the run editor should be shown
    signal problemChosen(string path)

    padding: 4

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        Label {
            text: panel.problems.errors + " errors, " + panel.problems.warnings + " warnings"
            opacity: 0.7
        }

        ListView {
            id: list

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.problems
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            delegate: ItemDelegate {
                id: entry

                required property string severity
                required property string path
                required property string message
                required property string location

                width: list.width
                contentItem: RowLayout {
                    spacing: 8
                    Label {
                        text: entry.severity === "error" ? "✖" : "⚠"
                        color: entry.severity === "error" ? "#e05040" : "#e0a030"
                    }
                    Label {
                        Layout.preferredWidth: 260
                        text: entry.path
                        elide: Text.ElideMiddle
                        font.family: "Consolas"
                    }
                    Label {
                        Layout.fillWidth: true
                        text: entry.message
                        elide: Text.ElideRight
                    }
                    Label {
                        text: entry.location
                        opacity: 0.6
                        elide: Text.ElideLeft
                        Layout.maximumWidth: 300
                    }
                }
                onClicked: {
                    WorkbenchRoot.runEditor.jumpTo(entry.path)
                    panel.problemChosen(entry.path)
                }
            }
        }
    }
}
