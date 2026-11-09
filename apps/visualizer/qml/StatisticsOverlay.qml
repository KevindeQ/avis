import QtQuick
import QtQuick.Controls

// The statistics overlay over the viewport (12 §6, Render menu): the scene statistics (08 §8.5, 2 Hz), the geometry
// budget's reduction level (12 §9.1) and the renderer's GPU timings (about 4 Hz), so a slow frame or a thinned-out
// picture can be traced to its cause. It takes no input.
Rectangle {
    id: overlay

    readonly property QtObject statistics: VisualizerDriver.statistics

    implicitWidth: content.implicitWidth + 16
    implicitHeight: content.implicitHeight + 12
    width: implicitWidth
    height: implicitHeight
    radius: 4
    color: Qt.rgba(0.06, 0.07, 0.09, 0.72)

    Column {
        id: content

        x: 8
        y: 6
        spacing: 4

        component Section: Column {
            property alias title: heading.text
            property alias text: body.text

            spacing: 1

            Label {
                id: heading
                color: "#9fb4d0"
                font.pixelSize: 11
                font.bold: true
            }
            Label {
                id: body
                color: "#e8ecf0"
                font.family: "Consolas"
                font.pixelSize: 11
                textFormat: Text.PlainText
            }
        }

        Section {
            title: "Scene"
            text: overlay.statistics.scene
        }
        Section {
            title: "Representation"
            text: overlay.statistics.representation
        }
        Section {
            title: "Renderer"
            text: overlay.statistics.gpu
        }
    }
}
