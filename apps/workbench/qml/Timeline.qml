import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The timeline strip under the viewport (12 §11.4): the run's markers by step, a lane per source (the World, the
// hosts, the Workbench's own), coloured by kind; the kinds that pause the run are drawn taller. The current step is a
// line. A click on a marker shows what happened, selects its entity and filters the log to its step.
Pane {
    id: strip

    readonly property QtObject timeline: WorkbenchRoot.timeline
    readonly property int lanes: Math.max(1, timeline.sources.length)
    readonly property real laneHeight: 12
    // The extent: at least one step, so a run's first marker isn't at both ends
    readonly property real extent: Math.max(1, timeline.lastStep)

    signal markerClicked()

    padding: 2
    implicitHeight: lanes * laneHeight + details.implicitHeight + 8

    function xOf(step) {
        return lane_area.width * Math.min(1, Math.max(0, step / strip.extent))
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 2

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: strip.lanes * strip.laneHeight
            spacing: 4

            // The lanes' names
            Column {
                Layout.preferredWidth: 80
                Layout.fillHeight: true
                Repeater {
                    model: strip.timeline.sources
                    delegate: Label {
                        required property string modelData
                        height: strip.laneHeight
                        width: 80
                        text: modelData
                        font.pixelSize: 10
                        elide: Text.ElideRight
                        opacity: 0.7
                    }
                }
            }

            Item {
                id: lane_area

                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                Repeater {
                    model: strip.lanes
                    delegate: Rectangle {
                        required property int index
                        y: index * strip.laneHeight
                        width: lane_area.width
                        height: strip.laneHeight
                        color: index % 2 === 0 ? Qt.rgba(0.5, 0.5, 0.5, 0.08) : "transparent"
                    }
                }

                // The current step
                Rectangle {
                    visible: strip.timeline.currentStep >= 0
                    x: strip.xOf(strip.timeline.currentStep)
                    width: 1
                    height: lane_area.height
                    color: palette.highlight
                }

                Repeater {
                    model: strip.timeline
                    delegate: Rectangle {
                        id: marker

                        required property int index
                        required property real step
                        required property int lane
                        required property color markerColor
                        required property bool pauses
                        required property string summary

                        x: strip.xOf(step) - width / 2
                        y: lane * strip.laneHeight + (pauses ? 0 : 2)
                        width: 3
                        height: strip.laneHeight - (pauses ? 0 : 4)
                        color: marker_hover.hovered ? Qt.lighter(marker.markerColor, 1.4) : marker.markerColor

                        HoverHandler {
                            id: marker_hover
                            margin: 3
                        }
                        TapHandler {
                            margin: 3
                            onTapped: {
                                strip.timeline.activate(marker.index)
                                strip.markerClicked()
                            }
                        }

                        ToolTip.visible: marker_hover.hovered
                        ToolTip.delay: 200
                        ToolTip.text: marker.summary
                    }
                }

                Label {
                    anchors.centerIn: parent
                    visible: strip.timeline.count === 0
                    text: strip.timeline.lastStep >= 0 ? "No markers yet" : "The run's markers show here"
                    font.pixelSize: 10
                    opacity: 0.5
                }
            }
        }

        Label {
            id: details

            Layout.fillWidth: true
            Layout.leftMargin: 84
            visible: text !== ""
            text: strip.timeline.details
            font.pixelSize: 11
            elide: Text.ElideRight
            textFormat: Text.PlainText
        }
    }
}
