import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// File → Screenshot → Custom Resolution… (12 §6.3): the width and height, from a preset or the last used value, and
// Include debug view. The renderer draws the viewport's camera at that size with 8 sub-frames; the size and the tick
// are kept in visualizer.yaml's `screenshots` section.
Dialog {
    id: dialog

    readonly property QtObject screenshots: VisualizerDriver.screenshots

    title: "Custom Resolution Screenshot"
    modal: true
    standardButtons: Dialog.Ok | Dialog.Cancel
    anchors.centerIn: parent

    // The preset matching the size, or the last entry ("custom")
    function presetIndex(width, height) {
        const presets = dialog.screenshots.presets
        for (let index = 0; index < presets.length; ++index) {
            if (presets[index].width === width && presets[index].height === height) {
                return index
            }
        }
        return presets.length
    }

    onAboutToShow: {
        width_box.value = dialog.screenshots.customWidth
        height_box.value = dialog.screenshots.customHeight
        debug_box.checked = dialog.screenshots.includeDebugView
        preset_box.currentIndex = dialog.presetIndex(width_box.value, height_box.value)
    }

    onOpened: preset_box.forceActiveFocus()
    onAccepted: dialog.screenshots.captureCustom(width_box.value, height_box.value, debug_box.checked)

    // Enter takes the screenshot from anywhere in the dialog
    Shortcut {
        sequences: ["Return", "Enter"]
        enabled: dialog.opened
        onActivated: dialog.accept()
    }

    GridLayout {
        columns: 2
        columnSpacing: 8
        rowSpacing: 6

        Label { text: "Preset" }
        ComboBox {
            id: preset_box
            Layout.fillWidth: true
            model: dialog.screenshots.presets.map(preset => preset.label).concat(["Custom"])
            onActivated: index => {
                if (index < dialog.screenshots.presets.length) {
                    width_box.value = dialog.screenshots.presets[index].width
                    height_box.value = dialog.screenshots.presets[index].height
                }
            }
        }

        Label { text: "Width" }
        SpinBox {
            id: width_box
            // Pixels, without the locale's digit grouping
            textFromValue: (value, locale) => value.toString()
            valueFromText: (text, locale) => parseInt(text) || 1
            from: 1
            to: dialog.screenshots.maximumWidth
            editable: true
            stepSize: 16
            onValueModified: preset_box.currentIndex = dialog.presetIndex(width_box.value, height_box.value)
        }

        Label { text: "Height" }
        SpinBox {
            id: height_box
            // Pixels, without the locale's digit grouping
            textFromValue: (value, locale) => value.toString()
            valueFromText: (text, locale) => parseInt(text) || 1
            from: 1
            to: dialog.screenshots.maximumHeight
            editable: true
            stepSize: 16
            onValueModified: preset_box.currentIndex = dialog.presetIndex(width_box.value, height_box.value)
        }

        CheckBox {
            id: debug_box
            Layout.columnSpan: 2
            text: "Include debug view"
        }

        Label {
            Layout.columnSpan: 2
            Layout.maximumWidth: 360
            text: "Saved to " + dialog.screenshots.folder
            wrapMode: Text.WrapAnywhere
            textFormat: Text.PlainText
            opacity: 0.7
        }
    }
}
