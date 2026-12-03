import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Log panel (12 §6): the last 10,000 records of every logger, with a level filter, a logger filter and a text
// search. Faults (error, critical) are highlighted. The list follows new records while it's scrolled to the end. The
// World's and hosts' records carry their source and step (12 §11.4); a timeline marker filters to its step.
Pane {
    id: panel

    readonly property QtObject records: WorkbenchRoot.log
    readonly property QtObject filter: WorkbenchRoot.logFilter
    readonly property var levels: ["trace", "debug", "info", "warn", "error", "critical"]

    padding: 4

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            ComboBox {
                id: level_box
                model: panel.levels.map(level => level + " and above")
                currentIndex: panel.filter.minimumLevel
                implicitWidth: 160
                onActivated: index => panel.filter.minimumLevel = index
            }

            ComboBox {
                id: logger_box
                model: ["all loggers"].concat(panel.records.loggers)
                implicitWidth: 160
                onActivated: index => panel.filter.logger = index === 0 ? "" : currentText
                // A new logger rebuilds the list: keep the chosen one
                onModelChanged: currentIndex = Math.max(0, model.indexOf(panel.filter.logger))
            }

            TextField {
                Layout.fillWidth: true
                placeholderText: "Search the messages"
                selectByMouse: true
                onTextChanged: panel.filter.text = text
            }

            // The step a timeline marker chose, across sources
            Button {
                visible: panel.filter.step >= 0
                text: "step " + panel.filter.step + " ✕"
                onClicked: panel.filter.step = -1
                ToolTip.visible: hovered
                ToolTip.delay: 500
                ToolTip.text: "Only the records of this step; click to show all"
            }

            Label {
                text: list.count + " / " + panel.records.count
                opacity: 0.7
            }

            Button {
                text: "Clear"
                onClicked: panel.records.clear()
            }
        }

        ListView {
            id: list

            // Scrolled to the end: new records stay in view
            property bool following: true

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.filter
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true

            onCountChanged: {
                if (list.following) {
                    Qt.callLater(list.positionViewAtEnd)
                }
            }
            onMovementEnded: list.following = list.atYEnd
            onAtYEndChanged: {
                if (list.atYEnd) {
                    list.following = true
                }
            }

            ScrollBar.vertical: ScrollBar {
                onPressedChanged: {
                    if (!pressed) {
                        list.following = list.atYEnd
                    } else {
                        list.following = false
                    }
                }
            }

            delegate: Rectangle {
                id: row

                required property string time
                required property string levelName
                required property string logger
                required property string thread
                required property string message
                required property bool fault
                required property string source
                required property real step

                width: ListView.view.width
                implicitHeight: line.implicitHeight + 2
                color: row.fault ? Qt.rgba(0.9, 0.2, 0.2, 0.25) : "transparent"

                Label {
                    id: line

                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    leftPadding: 4
                    rightPadding: 4
                    font.family: "Consolas"
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    text: row.time + "  " + row.levelName.padEnd(8)
                          + (row.source !== "" ? " <" + row.source + (row.step >= 0 ? " @" + row.step : "") + ">" : "")
                          + " [" + row.logger + "] " + row.message
                    font.bold: row.fault

                    HoverHandler {
                        id: line_hover
                    }

                    ToolTip.visible: line_hover.hovered && line.truncated
                    ToolTip.delay: 600
                    ToolTip.text: row.message + "\n[t:" + row.thread + "]"
                }
            }
        }
    }
}
