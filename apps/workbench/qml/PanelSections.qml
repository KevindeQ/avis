import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A process panel's sections (12.26): a title per section, then label and value rows. A marked row stands out (a
// privileged request used this run); a row naming a sensor has the Show in 3D toggle of its lidar.
ColumnLayout {
    id: sections_view

    property var sections: []
    // Show in 3D: the lidar's name and the new state
    signal lidarToggled(string sensor, bool shown)

    spacing: 4

    Repeater {
        model: sections_view.sections

        ColumnLayout {
            id: section
            required property var modelData
            Layout.fillWidth: true
            spacing: 1

            Label {
                text: section.modelData.title
                font.bold: true
                topPadding: 4
            }

            Repeater {
                model: section.modelData.rows

                RowLayout {
                    id: row_view
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        Layout.preferredWidth: 180
                        leftPadding: 8
                        text: row_view.modelData.label
                        elide: Text.ElideRight
                        opacity: 0.75
                    }
                    Label {
                        Layout.fillWidth: true
                        text: row_view.modelData.value
                        elide: Text.ElideRight
                        font.bold: row_view.modelData.marked
                        color: row_view.modelData.marked ? palette.highlight : palette.windowText
                    }
                    CheckBox {
                        visible: row_view.modelData.sensor !== ""
                        text: "Show in 3D"
                        checked: row_view.modelData.shown
                        onToggled: sections_view.lidarToggled(row_view.modelData.sensor, checked)
                    }
                }
            }
        }
    }
}
