import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A host panel (12 §6, 12.26): the host's connection, model, sensors (Show in 3D on lidars), privileged requests,
// actuation delay, timings, and its debug layers
ScrollView {
    id: panel

    property string host
    property var sections: []
    property QtObject layers

    contentWidth: availableWidth
    clip: true

    ColumnLayout {
        width: panel.availableWidth - 16
        x: 8
        spacing: 4

        PanelSections {
            Layout.fillWidth: true
            sections: panel.sections
            onLidarToggled: (sensor, shown) => WorkbenchRoot.processPanels.setLidarShown(panel.host, sensor, shown)
        }

        Label {
            text: "Debug layers"
            font.bold: true
            topPadding: 4
        }
        Label {
            leftPadding: 8
            text: "None known yet"
            opacity: 0.6
            visible: layer_list.count === 0
        }
        Repeater {
            id: layer_list
            model: panel.layers

            CheckBox {
                required property int index
                required property string name
                required property string path
                required property int depth
                required property bool allOn
                required property bool someOn
                leftPadding: 8 + 16 * Math.max(0, depth - 1)
                text: name + (someOn ? "  (some)" : "")
                checked: allOn
                onToggled: panel.layers.setChecked(index, checked)
                ToolTip.visible: hovered && path.length > 0
                ToolTip.delay: 500
                ToolTip.text: path
            }
        }
    }
}
