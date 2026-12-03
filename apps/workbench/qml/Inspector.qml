import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The inspector (12 §6): the selected entity, read-only. Its update stamps, reflected components with their units,
// the Driver's properties grouped by their dotted keys, and its world bounds. The rows refresh in place as the
// simulation thread posts new values (up to 20 Hz), so what's collapsed stays collapsed.
Pane {
    id: panel

    readonly property QtObject inspector: WorkbenchRoot.inspector

    // The entity whose rows were expanded last: a new one starts fully expanded
    property string expandedFor

    padding: 4

    Connections {
        target: panel.inspector
        function onEntity_changed() {
            if (panel.inspector.hasEntity && panel.inspector.entityId !== panel.expandedFor) {
                panel.expandedFor = panel.inspector.entityId
                Qt.callLater(() => tree_view.expandRecursively())
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Label {
                text: "Inspector"
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                visible: panel.inspector.hasEntity
                text: panel.inspector.entityName + "  #" + panel.inspector.entityId
                elide: Text.ElideRight
                textFormat: Text.PlainText
            }

            Label {
                visible: panel.inspector.hasEntity && panel.inspector.stale
                text: "stale"
                color: "#e08a1e"
            }
        }

        Label {
            Layout.fillWidth: true
            visible: !panel.inspector.hasEntity
            text: "Nothing selected: click an entity in the viewport or the scene tree."
            wrapMode: Text.WordWrap
            opacity: 0.7
        }

        // Keeps the header at the top while there are no rows
        Item {
            Layout.fillHeight: true
            visible: !panel.inspector.hasEntity
        }

        TreeView {
            id: tree_view

            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: panel.inspector.hasEntity
            clip: true
            model: panel.inspector
            boundsBehavior: Flickable.StopAtBounds
            columnWidthProvider: () => tree_view.width

            ScrollBar.vertical: ScrollBar {}

            delegate: Item {
                id: entry

                required property TreeView treeView
                required property bool expanded
                required property bool hasChildren
                required property int depth
                required property int row

                required property string name
                required property string value
                required property string unit
                required property bool group
                required property string signal

                // The names' column, at least 90 px
                readonly property real nameWidth: Math.max(90, tree_view.width * 0.4)

                implicitWidth: tree_view.width
                implicitHeight: 22

                TapHandler {
                    enabled: entry.hasChildren
                    onTapped: entry.treeView.toggleExpanded(entry.row)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 2
                    anchors.rightMargin: 4
                    spacing: 4

                    Item {
                        Layout.preferredWidth: entry.depth * 12
                    }

                    Label {
                        Layout.preferredWidth: 12
                        text: entry.hasChildren ? (entry.expanded ? "▾" : "▸") : ""
                        opacity: 0.8
                    }

                    Label {
                        Layout.preferredWidth: Math.max(20, entry.nameWidth - entry.depth * 12 - 16)
                        text: entry.name
                        font.bold: entry.group && entry.depth === 0
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        opacity: entry.group ? 1.0 : 0.8
                    }

                    Label {
                        id: value_label

                        Layout.fillWidth: true
                        text: entry.value
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        font.family: "Consolas"

                        HoverHandler {
                            id: value_hover
                        }

                        ToolTip.visible: value_hover.hovered && value_label.truncated
                        ToolTip.delay: 600
                        ToolTip.text: entry.value
                    }

                    Label {
                        visible: entry.unit !== ""
                        text: entry.unit
                        opacity: 0.6
                    }

                    // A numeric property is a signal (12 §11.3): plot it over the run so far
                    ToolButton {
                        visible: entry.signal !== ""
                        text: "Plot"
                        font.pixelSize: 11
                        implicitHeight: 20
                        padding: 2
                        enabled: WorkbenchRoot.plots.signalNames.length > 0
                        onClicked: WorkbenchRoot.plots.plotProperty(WorkbenchRoot.inspector.entityId, entry.signal)
                        ToolTip.visible: hovered
                        ToolTip.delay: 500
                        ToolTip.text: enabled ? "Plot " + entry.signal + " in the Plots tab"
                                              : "Plots come with a run"
                    }
                }
            }
        }
    }
}
