import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Render → Exposure… (12 §6, 11 §10.3): automatic exposure, or a manual EV100. Changes apply as they're made, from the
// next frame; Close keeps them.
Dialog {
    id: dialog

    readonly property QtObject options: VisualizerDriver.renderOptions

    title: "Exposure"
    modal: false
    standardButtons: Dialog.Close
    anchors.centerIn: parent

    ColumnLayout {
        spacing: 6

        CheckBox {
            text: "Automatic (histogram and adaptation)"
            checked: dialog.options.automaticExposure
            onToggled: dialog.options.automaticExposure = checked
        }

        RowLayout {
            enabled: !dialog.options.automaticExposure
            spacing: 8

            Label { text: "EV100" }

            Slider {
                id: ev_slider
                Layout.preferredWidth: 260
                from: -6
                to: 20
                stepSize: 0.25
                value: dialog.options.ev100
                onMoved: dialog.options.ev100 = value
            }

            Label {
                Layout.preferredWidth: 48
                text: dialog.options.ev100.toFixed(2)
                font.family: "Consolas"
            }
        }

        Label {
            text: "Lower values brighten the image: about 15 for a sunny day, 10 for an overcast one."
            opacity: 0.7
        }
    }
}
