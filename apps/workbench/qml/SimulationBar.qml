import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The simulation bar (12 §6): the clock's controls, the speed, the time, the step, the effective speed, what a long
// step waits for, and a status light per process (the World, then each host), from the simulation thread's status
// messages. Without a run the status reads "local scene".
ToolBar {
    id: bar

    readonly property QtObject status: WorkbenchRoot.simulationStatus

    RowLayout {
        anchors.fill: parent
        spacing: 6

        ToolButton {
            text: "▶"
            Accessible.name: "Start"
            enabled: bar.status.canStart || bar.status.canResume
            onClicked: bar.status.canStart ? WorkbenchRoot.startSimulation() : WorkbenchRoot.resumeSimulation()
            ToolTip.visible: hovered
            ToolTip.delay: 300
            ToolTip.text: bar.status.canStart ? "Start" : "Resume"
        }
        ToolButton {
            text: "❚❚"
            Accessible.name: "Pause"
            enabled: bar.status.canPause
            onClicked: WorkbenchRoot.pauseSimulation()
        }
        ToolButton {
            text: "⏭︎" // U+FE0E: drawn as text, not an emoji
            Accessible.name: "Step"
            enabled: bar.status.canStep
            onClicked: WorkbenchRoot.stepSimulation()
        }
        ToolButton {
            text: "■"
            Accessible.name: "Stop"
            enabled: bar.status.canStop
            onClicked: WorkbenchRoot.stopSimulation()
        }

        ToolSeparator {}

        Label {
            text: "speed"
        }
        ComboBox {
            model: ["0.1x", "0.25x", "0.5x", "1x", "2x", "4x", "10x", "max"]
            currentIndex: 3
            implicitWidth: 80
            onActivated: (index) => WorkbenchRoot.setSimulationSpeed(model[index])
        }

        ToolSeparator {}

        Label {
            text: bar.status.time
            font.family: "Consolas"
        }
        Label {
            text: bar.status.step
            font.family: "Consolas"
        }
        Label {
            text: bar.status.effectiveSpeed
            visible: text !== ""
            font.family: "Consolas"
        }

        Label {
            text: bar.status.pausedBy !== "" ? bar.status.pausedBy : bar.status.longStep
            visible: text !== ""
            elide: Text.ElideRight
            Layout.maximumWidth: 360
        }

        Item {
            Layout.fillWidth: true
        }

        // A light per process, the World first (12 §6)
        Repeater {
            model: bar.status.processes
            delegate: Row {
                required property var modelData
                spacing: 4

                Rectangle {
                    width: 10
                    height: 10
                    radius: 5
                    anchors.verticalCenter: parent.verticalCenter
                    color: modelData.color
                }
                Label {
                    text: modelData.id
                }

                HoverHandler {
                    id: light_hover
                }

                ToolTip.visible: light_hover.hovered
                ToolTip.delay: 300
                ToolTip.text: modelData.tooltip
            }
        }

        Label {
            text: "Driver: " + bar.status.driver
            visible: bar.status.local
            rightPadding: 8

            HoverHandler {
                id: driver_hover
            }

            ToolTip.visible: driver_hover.hovered
            ToolTip.delay: 300
            ToolTip.text: bar.status.local
                          ? "No Driver: the Workbench shows a local scene (" + bar.status.state + ")"
                          : bar.status.state
        }
    }
}
