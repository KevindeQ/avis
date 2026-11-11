import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Render Debug panel (12 §6, 11 §11): the last frame's passes (queue colour, GPU time, culled) and resources
// (qualified name, format, size, aliased), the transient memory, and the debug blit of the selected resource with its
// mode, channels, range, mip and slice, fullscreen or picture-in-picture. Alt + hover over the viewport reads the
// texel under the cursor. Refreshes about 4 times a second.
Pane {
    id: panel

    readonly property QtObject debug: VisualizerDriver.renderDebug

    padding: 4

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            Label {
                text: panel.debug.summary
                textFormat: Text.PlainText
            }

            Label {
                Layout.fillWidth: true
                text: panel.debug.memory
                textFormat: Text.PlainText
                elide: Text.ElideRight
                opacity: 0.8
            }
        }

        SplitView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            orientation: Qt.Horizontal

            // ---- passes ----
            ColumnLayout {
                SplitView.preferredWidth: 300
                SplitView.minimumWidth: 160
                spacing: 2

                Label {
                    text: "Passes"
                    font.bold: true
                }

                ListView {
                    id: pass_list

                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: panel.debug.passes
                    boundsBehavior: Flickable.StopAtBounds
                    reuseItems: true

                    ScrollBar.vertical: ScrollBar {}

                    delegate: Item {
                        id: pass_row

                        required property string name
                        required property string queue
                        required property color queueColor
                        required property string gpu
                        required property bool culled

                        width: ListView.view.width
                        implicitHeight: 20
                        opacity: pass_row.culled ? 0.45 : 1.0

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 4
                            anchors.rightMargin: 18
                            spacing: 6

                            Rectangle {
                                Layout.preferredWidth: 10
                                Layout.preferredHeight: 10
                                radius: 2
                                color: pass_row.queueColor

                                HoverHandler {
                                    id: queue_hover
                                }

                                ToolTip.visible: queue_hover.hovered
                                ToolTip.text: pass_row.queue
                            }

                            Label {
                                Layout.fillWidth: true
                                text: pass_row.name + (pass_row.culled ? "  (culled)" : "")
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.strikeout: pass_row.culled
                            }

                            Label {
                                text: pass_row.gpu
                                font.family: "Consolas"
                                opacity: 0.8
                            }
                        }
                    }
                }
            }

            // ---- resources ----
            ColumnLayout {
                SplitView.preferredWidth: 460
                SplitView.minimumWidth: 200
                spacing: 2

                Label {
                    text: "Resources (click one of the view's to show it)"
                    font.bold: true
                }

                ListView {
                    id: resource_list

                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: panel.debug.resources
                    boundsBehavior: Flickable.StopAtBounds
                    reuseItems: true

                    ScrollBar.vertical: ScrollBar {}

                    delegate: Rectangle {
                        id: resource_row

                        required property string name
                        required property string kind
                        required property string format
                        required property string size
                        required property bool aliased
                        required property bool imported
                        required property bool selectable
                        required property bool selected

                        width: ListView.view.width
                        implicitHeight: 20
                        color: resource_row.selected ? palette.highlight :
                               resource_hover.hovered && resource_row.selectable ? Qt.rgba(0.5, 0.5, 0.5, 0.15) :
                                                                                     "transparent"

                        HoverHandler {
                            id: resource_hover
                        }

                        TapHandler {
                            enabled: resource_row.selectable
                            onTapped: panel.debug.selectResource(resource_row.name)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 4
                            anchors.rightMargin: 18
                            spacing: 6

                            Label {
                                Layout.fillWidth: true
                                text: resource_row.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                opacity: resource_row.selectable ? 1.0 : 0.6
                                color: resource_row.selected ? palette.highlightedText : palette.windowText
                            }

                            Label {
                                text: resource_row.kind === "texture" ? resource_row.format : "buffer"
                                font.family: "Consolas"
                                opacity: 0.7
                                color: resource_row.selected ? palette.highlightedText : palette.windowText
                            }

                            Label {
                                Layout.preferredWidth: 150
                                text: resource_row.size
                                elide: Text.ElideRight
                                opacity: 0.7
                                color: resource_row.selected ? palette.highlightedText : palette.windowText
                            }

                            Label {
                                Layout.preferredWidth: 56
                                text: resource_row.imported ? "imported" : resource_row.aliased ? "aliased" : ""
                                color: resource_row.aliased ? "#3aa85a" : palette.windowText
                                opacity: 0.8
                            }
                        }
                    }
                }
            }

            // ---- the debug view ----
            ScrollView {
                SplitView.fillWidth: true
                SplitView.minimumWidth: 240
                contentWidth: availableWidth
                clip: true

                ColumnLayout {
                    width: parent.width
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true

                        Label {
                            Layout.fillWidth: true
                            text: panel.debug.hasSelection ? panel.debug.selectedResource : "No resource selected"
                            font.bold: true
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                        }

                        CheckBox {
                            text: "Show"
                            enabled: panel.debug.hasSelection
                            checked: panel.debug.shown
                            onToggled: panel.debug.shown = checked
                        }

                        Button {
                            text: "Clear"
                            enabled: panel.debug.hasSelection
                            onClicked: panel.debug.clearSelection()
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 8
                        rowSpacing: 2
                        enabled: panel.debug.hasSelection

                        Label { text: "Mode" }
                        ComboBox {
                            Layout.fillWidth: true
                            model: panel.debug.modes
                            currentIndex: panel.debug.mode
                            onActivated: index => panel.debug.mode = index
                        }

                        Label { text: "Channels" }
                        RowLayout {
                            enabled: panel.debug.mode === 0 // raw
                            Repeater {
                                model: ["R", "G", "B", "A"]
                                delegate: CheckBox {
                                    required property string modelData
                                    required property int index
                                    text: modelData
                                    checked: (panel.debug.channels & (1 << index)) !== 0
                                    onToggled: panel.debug.channels = checked ? panel.debug.channels | (1 << index) :
                                                                                panel.debug.channels & ~(1 << index)
                                }
                            }
                        }

                        Label { text: "Range" }
                        RowLayout {
                            TextField {
                                Layout.preferredWidth: 90
                                text: panel.debug.rangeMinimum.toString()
                                validator: DoubleValidator {}
                                selectByMouse: true
                                onEditingFinished: panel.debug.rangeMinimum = Number(text)
                            }
                            Label { text: "to" }
                            TextField {
                                Layout.preferredWidth: 90
                                text: panel.debug.rangeMaximum.toString()
                                validator: DoubleValidator {}
                                selectByMouse: true
                                onEditingFinished: panel.debug.rangeMaximum = Number(text)
                            }
                        }

                        Label { text: "Mip / slice" }
                        RowLayout {
                            SpinBox {
                                from: 0
                                to: Math.max(0, panel.debug.mipCount - 1)
                                value: panel.debug.mip
                                onValueModified: panel.debug.mip = value
                            }
                            SpinBox {
                                from: 0
                                to: Math.max(0, panel.debug.sliceCount - 1)
                                value: panel.debug.slice
                                onValueModified: panel.debug.slice = value
                            }
                        }

                        Label { text: "Layout" }
                        RowLayout {
                            RadioButton {
                                text: "Fullscreen"
                                checked: !panel.debug.pictureInPicture
                                onToggled: if (checked) panel.debug.pictureInPicture = false
                            }
                            RadioButton {
                                text: "Picture in picture"
                                checked: panel.debug.pictureInPicture
                                onToggled: if (checked) panel.debug.pictureInPicture = true
                            }
                        }

                        Label { text: "Corner / scale" }
                        RowLayout {
                            enabled: panel.debug.pictureInPicture
                            ComboBox {
                                model: ["top left", "top right", "bottom left", "bottom right"]
                                currentIndex: panel.debug.corner
                                onActivated: index => panel.debug.corner = index
                            }
                            Slider {
                                Layout.fillWidth: true
                                from: 0.1
                                to: 1.0
                                stepSize: 0.05
                                value: panel.debug.scale
                                onMoved: panel.debug.scale = value
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        text: panel.debug.inspectedValue !== "" ? panel.debug.inspectedValue :
                                                                  "Hold Alt and hover the viewport to read a texel."
                        font.family: panel.debug.inspectedValue !== "" ? "Consolas" : Qt.application.font.family
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                        opacity: panel.debug.inspectedValue !== "" ? 1.0 : 0.7
                    }
                }
            }
        }
    }
}
