import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The run editor (12 §6.1): a tab per file of the open run (the scenario, the world setup, each host setup), the
// current tab's values as a form, the changed files to accept before Start (04 §2.6), and why editing is refused
// while the simulation isn't stopped. Each field checks as you type and commits on Enter or when it loses focus; the
// edits go on the one undo stack (Edit → Undo). Parameter forms come from the bound processes' schemas, with the raw
// YAML as the fallback.
Pane {
    id: panel

    readonly property QtObject editor: WorkbenchRoot.runEditor

    padding: 4

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            TabBar {
                id: file_tabs
                Layout.fillWidth: true
                currentIndex: panel.editor.currentTab
                onCurrentIndexChanged: panel.editor.currentTab = currentIndex

                Repeater {
                    model: panel.editor.tabs
                    delegate: TabButton {
                        required property string modelData
                        text: modelData
                        width: implicitWidth
                    }
                }
            }

            Button {
                text: "Add Host"
                visible: panel.editor.currentKind === "scenario"
                enabled: panel.editor.editingAllowed
                onClicked: panel.editor.addHost()
            }
            Button {
                text: "Add Spawn"
                visible: panel.editor.currentKind === "world_setup"
                enabled: panel.editor.editingAllowed
                onClicked: panel.editor.addSpawn()
            }
            Button {
                text: panel.editor.pickingSpawn === -2 ? "Click the Ground…" : "Pick New Spawn"
                visible: panel.editor.currentKind === "world_setup"
                enabled: panel.editor.editingAllowed
                checkable: true
                checked: panel.editor.pickingSpawn === -2
                onClicked: panel.editor.pickSpawn(checked ? -2 : -1)
                ToolTip.visible: hovered
                ToolTip.delay: 500
                ToolTip.text: "Click the world mesh in the viewport: a pose spawn on the ground there"
            }
            Button {
                text: "Add Sensor"
                visible: panel.editor.currentKind === "host_setup"
                enabled: panel.editor.editingAllowed
                onClicked: panel.editor.addSensor()
            }
        }

        // Why editing is refused, or what the last command couldn't do
        Label {
            Layout.fillWidth: true
            visible: !panel.editor.editingAllowed || panel.editor.message !== ""
            text: !panel.editor.editingAllowed
                  ? "The run can be edited only while the simulation is stopped; the visualization settings can be changed now."
                  : panel.editor.message
            wrapMode: Text.Wrap
            padding: 4
            color: "white"
            background: Rectangle {
                color: panel.editor.editingAllowed ? "#8a3a2a" : "#5a5a2a"
                radius: 3
            }
        }

        // Files changed since they were pinned: Start waits until they're accepted
        RowLayout {
            Layout.fillWidth: true
            visible: panel.editor.changedFiles.length > 0
            Label {
                Layout.fillWidth: true
                text: "Changed since pinned: " + panel.editor.changedFiles.join("; ")
                wrapMode: Text.Wrap
                color: "#e0a030"
            }
            Button {
                text: "Accept Changes"
                onClicked: panel.editor.acceptChanges()
            }
        }

        ListView {
            id: rows

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.editor
            boundsBehavior: Flickable.StopAtBounds
            spacing: 2
            ScrollBar.vertical: ScrollBar {}

            section.property: "section"
            section.delegate: Label {
                required property string section
                width: rows.width
                text: section
                font.bold: true
                topPadding: 8
                bottomPadding: 2
            }

            // A problem's row
            Connections {
                target: panel.editor
                function onFocus_changed() {
                    if (panel.editor.focusPath === "")
                        return
                    const row = panel.editor.indexOfPath(panel.editor.focusPath)
                    if (row >= 0) {
                        rows.positionViewAtIndex(row, ListView.Center)
                        rows.currentIndex = row
                    }
                }
            }

            highlight: Rectangle {
                color: palette.highlight
                opacity: 0.2
            }
            highlightMoveDuration: 0

            delegate: RowLayout {
                id: row

                required property int index
                required property string path
                required property string label
                required property string kind
                required property string value
                required property var options
                required property string hint
                required property string problem
                required property bool editable
                required property int item

                // What the field's text fails, as typed
                property string typed_error: ""

                width: rows.width
                spacing: 8

                function commit(text) {
                    row.typed_error = panel.editor.check(row.index, text)
                    if (row.typed_error === "")
                        panel.editor.setValue(row.index, text)
                }

                Label {
                    Layout.preferredWidth: 170
                    Layout.alignment: Qt.AlignTop
                    topPadding: 6
                    text: row.label
                    elide: Text.ElideRight
                    ToolTip.visible: label_hover.hovered
                    ToolTip.delay: 500
                    ToolTip.text: row.path
                    HoverHandler { id: label_hover }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0

                    Loader {
                        Layout.fillWidth: true
                        sourceComponent: {
                            switch (row.kind) {
                            case "boolean": return boolean_editor
                            case "choice": return choice_editor
                            case "multiline": return multiline_editor
                            case "readonly": return readonly_editor
                            default: return text_editor
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: text !== ""
                        text: row.typed_error !== "" ? row.typed_error : row.problem
                        color: "#e05040"
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: row.hint !== ""
                        text: row.hint
                        opacity: 0.6
                        font.pointSize: 8
                        wrapMode: Text.Wrap
                    }
                }

                Button {
                    visible: row.kind === "pose"
                    text: panel.editor.pickingSpawn === row.item ? "Click…" : "Pick"
                    enabled: row.editable
                    checkable: true
                    checked: panel.editor.pickingSpawn === row.item
                    onClicked: panel.editor.pickSpawn(checked ? row.item : -1)
                }
                Button {
                    // A host's, a spawn's or a sensor's first row removes it
                    visible: row.item >= 0 && (row.path.endsWith("].id") || row.path.endsWith("].name"))
                    text: "Remove"
                    enabled: row.editable
                    onClicked: {
                        if (row.path.startsWith("hosts["))
                            panel.editor.removeHost(row.item)
                        else if (row.path.startsWith("world.spawns["))
                            panel.editor.removeSpawn(row.item)
                        else
                            panel.editor.removeSensor(row.item)
                    }
                }

                Component {
                    id: text_editor
                    TextField {
                        text: row.value
                        enabled: row.editable
                        selectByMouse: true
                        onTextEdited: row.typed_error = panel.editor.check(row.index, text)
                        onEditingFinished: if (text !== row.value) row.commit(text)
                    }
                }
                Component {
                    id: multiline_editor
                    TextArea {
                        text: row.value
                        enabled: row.editable
                        selectByMouse: true
                        font.family: "Consolas"
                        wrapMode: TextEdit.NoWrap
                        onEditingFinished: if (text !== row.value) row.commit(text)
                    }
                }
                Component {
                    id: boolean_editor
                    CheckBox {
                        checked: row.value === "true"
                        enabled: row.editable
                        onToggled: row.commit(checked ? "true" : "false")
                    }
                }
                Component {
                    id: choice_editor
                    ComboBox {
                        editable: true
                        enabled: row.editable
                        model: row.options
                        editText: row.value
                        Component.onCompleted: editText = row.value
                        onActivated: index => row.commit(textAt(index))
                        onAccepted: row.commit(editText)
                    }
                }
                Component {
                    id: readonly_editor
                    Label {
                        topPadding: 6
                        text: row.value
                        elide: Text.ElideMiddle
                        opacity: 0.8
                    }
                }
            }
        }
    }
}
