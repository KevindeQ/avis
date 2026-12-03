import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Plots tab (12 §11.3): plots of the run history's signals over simulation time, several per plot with their
// units, the current step as a cursor. A click shows the values and the markers at that step; the run doesn't move.
Pane {
    id: panel

    readonly property QtObject plots: WorkbenchRoot.plots

    padding: 4

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            ComboBox {
                id: signal_box
                Layout.preferredWidth: 280
                model: panel.plots.signalNames
                displayText: count > 0 ? currentText : "No signals yet"
                enabled: count > 0
            }
            Button {
                text: "New Plot"
                enabled: signal_box.count > 0
                onClicked: panel.plots.addPlot([signal_box.currentText])
            }
            Label {
                Layout.fillWidth: true
                text: panel.plots.plotCount === 0
                      ? "Numeric properties are signals: choose one, or use the inspector's Plot button."
                      : ""
                opacity: 0.6
                elide: Text.ElideRight
            }
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Column {
                width: panel.availableWidth - 12
                spacing: 6

                Repeater {
                    model: panel.plots.plotCount
                    delegate: Rectangle {
                        id: plot

                        required property int index
                        property var names: panel.plots.plotSignals(index)
                        property string inspected: ""

                        width: parent.width
                        height: 170
                        color: "transparent"
                        border.color: Qt.rgba(0.5, 0.5, 0.5, 0.3)
                        radius: 3

                        Connections {
                            target: panel.plots
                            function onPlots_changed() {
                                plot.names = panel.plots.plotSignals(plot.index)
                                canvas.requestPaint()
                            }
                            function onData_changed() {
                                canvas.requestPaint()
                            }
                            function onCurrent_changed() {
                                canvas.requestPaint()
                            }
                        }

                        RowLayout {
                            id: header
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 4
                            spacing: 6

                            Repeater {
                                model: plot.names
                                delegate: Label {
                                    required property string modelData
                                    required property int index
                                    text: "■ " + modelData + " ✕"
                                    color: canvas.colors[index] !== undefined ? canvas.colors[index] : palette.text
                                    font.pixelSize: 11
                                    TapHandler {
                                        onTapped: panel.plots.removeSignal(plot.index, modelData)
                                    }
                                }
                            }
                            ComboBox {
                                id: add_box
                                implicitWidth: 160
                                implicitHeight: 22
                                font.pixelSize: 11
                                model: panel.plots.signalNames
                                displayText: "Add signal"
                                onActivated: index => panel.plots.addSignal(plot.index, textAt(index))
                            }
                            Item {
                                Layout.fillWidth: true
                            }
                            ToolButton {
                                text: "Remove"
                                font.pixelSize: 11
                                implicitHeight: 22
                                onClicked: panel.plots.removePlot(plot.index)
                            }
                        }

                        Canvas {
                            id: canvas

                            property var colors: []
                            property var range: ({ minimum: 0, maximum: 1, duration: 0 })

                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: header.bottom
                            anchors.bottom: inspected_label.top
                            anchors.margins: 4

                            function xOf(seconds) {
                                return width * (range.duration > 0 ? seconds / range.duration : 0)
                            }
                            function yOf(value) {
                                const span = range.maximum - range.minimum
                                return height - 2 - (height - 4) * (value - range.minimum) / span
                            }

                            onWidthChanged: requestPaint()
                            onHeightChanged: requestPaint()

                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.reset()
                                const data = panel.plots.series(plot.index, Math.max(1, Math.floor(width)))
                                range = data
                                const used = []
                                ctx.lineWidth = 1.5
                                for (const curve of data.curves) {
                                    used.push(String(curve.color))
                                    ctx.strokeStyle = curve.color
                                    ctx.beginPath()
                                    const points = curve.points
                                    for (let i = 0; i + 1 < points.length; i += 2) {
                                        const x = xOf(points[i])
                                        const y = yOf(points[i + 1])
                                        if (i === 0) {
                                            ctx.moveTo(x, y)
                                        } else {
                                            ctx.lineTo(x, y)
                                        }
                                    }
                                    ctx.stroke()
                                }
                                colors = used

                                // The current step
                                ctx.strokeStyle = palette.highlight
                                ctx.lineWidth = 1
                                ctx.beginPath()
                                const cursor = xOf(panel.plots.currentTime)
                                ctx.moveTo(cursor, 0)
                                ctx.lineTo(cursor, height)
                                ctx.stroke()

                                // The range, with the first curve's unit
                                ctx.fillStyle = palette.text
                                ctx.font = "10px sans-serif"
                                const unit = data.curves.length > 0 && data.curves[0].unit !== "" ? " " + data.curves[0].unit : ""
                                ctx.fillText(Number(data.maximum).toPrecision(4) + unit, 2, 10)
                                ctx.fillText(Number(data.minimum).toPrecision(4) + unit, 2, height - 2)
                                ctx.fillText(Number(data.duration).toFixed(1) + " s", width - 40, height - 2)
                            }

                            TapHandler {
                                onTapped: point => {
                                    const seconds = canvas.range.duration * point.position.x / Math.max(1, canvas.width)
                                    plot.inspected = panel.plots.inspect(plot.index, seconds)
                                }
                            }
                        }

                        Label {
                            id: inspected_label
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 4
                            text: plot.inspected.replace(/\n/g, "   ·   ")
                            visible: text !== ""
                            height: visible ? implicitHeight : 0
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            textFormat: Text.PlainText

                            HoverHandler {
                                id: inspected_hover
                            }
                            ToolTip.visible: inspected_hover.hovered && plot.inspected !== ""
                            ToolTip.text: plot.inspected
                        }
                    }
                }
            }
        }
    }
}
