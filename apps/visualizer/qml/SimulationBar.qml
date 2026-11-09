import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The simulation bar (12 §6): the clock's controls, the speed, the time, the step, the effective speed and the
// Driver's status, from the simulation thread's status messages. The controls drive a Driver's run, so they wait for
// Part B; in Part A the status reads "local scene".
ToolBar {
    id: bar

    readonly property QtObject status: VisualizerDriver.simulationStatus

    // A control that can't be used yet, with a tooltip saying why. The hover handler sits on an enabled wrapper:
    // a disabled control gets no hover.
    component PendingControl: Item {
        id: pending

        default property alias control: holder.data
        property string reason: "Comes with Driver support (Part B)"

        implicitWidth: holder.childrenRect.width
        implicitHeight: holder.childrenRect.height

        Item {
            id: holder
            anchors.fill: parent
            enabled: false
        }

        HoverHandler {
            id: hover
        }

        ToolTip.visible: hover.hovered
        ToolTip.delay: 300
        ToolTip.text: pending.reason
    }

    RowLayout {
        anchors.fill: parent
        spacing: 6

        PendingControl {
            ToolButton { text: "▶"; Accessible.name: "Start" }
        }
        PendingControl {
            ToolButton { text: "❚❚"; Accessible.name: "Pause" }
        }
        PendingControl {
            ToolButton { text: "⏭︎"; Accessible.name: "Step" } // U+FE0E: drawn as text, not an emoji
        }
        PendingControl {
            ToolButton { text: "■"; Accessible.name: "Stop" }
        }

        ToolSeparator {}

        Label {
            text: "speed"
        }
        PendingControl {
            ComboBox {
                model: ["0.1x", "0.25x", "0.5x", "1x", "2x", "4x", "10x", "max"]
                currentIndex: 3
                implicitWidth: 80
            }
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

        Item {
            Layout.fillWidth: true
        }

        Label {
            text: "Driver: " + bar.status.driver
            rightPadding: 8

            HoverHandler {
                id: driver_hover
            }

            ToolTip.visible: driver_hover.hovered
            ToolTip.delay: 300
            ToolTip.text: bar.status.local
                          ? "No Driver: the Visualizer shows a local scene (" + bar.status.state + ")"
                          : bar.status.state
        }
    }
}
