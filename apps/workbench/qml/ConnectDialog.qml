import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Simulation → Connect… (12 §6.2): the Worlds and hosts scouting found, with their details, conflicts and who they're
// bound to. One World is picked, and for each host the open scenario names, a host; Connect binds them, and
// disconnects what was deselected. Opening the dialog scouts when nothing has been looked for yet.
Dialog {
    id: dialog

    readonly property QtObject connections: WorkbenchRoot.connections

    // The picked World's id, and the picked host per scenario host; empty = none. Taken from what's bound when the
    // dialog opens, and again when a command finishes.
    property string pickedWorld: ""
    property var pickedHosts: ({})

    title: "Connect"
    modal: true
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 64 : 760, 760)

    function pickBound() {
        dialog.pickedWorld = dialog.connections.world
        const hosts = {}
        for (const entry of dialog.connections.scenarioHosts) {
            hosts[entry.slot] = entry.host
        }
        dialog.pickedHosts = hosts
    }

    function pickHost(slot, host) {
        const hosts = Object.assign({}, dialog.pickedHosts)
        for (const other in hosts) {
            if (host !== "" && hosts[other] === host) {
                hosts[other] = "" // a host takes one place
            }
        }
        hosts[slot] = host
        dialog.pickedHosts = hosts
    }

    onAboutToShow: {
        dialog.pickBound()
        if (!dialog.connections.searched && !dialog.connections.busy) {
            dialog.connections.refresh()
        }
    }

    Connections {
        target: dialog.connections
        property bool wasBusy: false
        function onState_changed() {
            if (wasBusy && !dialog.connections.busy) {
                dialog.pickBound()
            }
            wasBusy = dialog.connections.busy
        }
    }

    // One World or host
    component PeerRow: ItemDelegate {
        id: row

        required property var peer
        property bool picked: false
        property bool pickable: true

        width: ListView.view ? ListView.view.width : implicitWidth
        enabled: row.peer.selectable || !row.pickable
        ToolTip.visible: hovered
        ToolTip.delay: 400
        ToolTip.text: row.peer.details

        contentItem: RowLayout {
            spacing: 8
            RadioButton {
                visible: row.pickable
                checked: row.picked
                enabled: row.peer.selectable
                onClicked: row.clicked()
                padding: 0
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0
                Label {
                    Layout.fillWidth: true
                    text: row.peer.id + "  on " + row.peer.machine + (row.peer.debug ? "  (debug mode)" : "")
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.bold: row.peer.bound
                }
                Label {
                    Layout.fillWidth: true
                    text: "version " + row.peer.version + " · protocol " + row.peer.protocol + " · World–host API "
                          + row.peer.api + " · " + (row.peer.catalogue === "" ? "empty catalogue" : row.peer.catalogue)
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    opacity: 0.7
                }
            }
            Label {
                text: row.peer.status + (row.peer.slot ? " as " + row.peer.slot : "")
                textFormat: Text.PlainText
                color: row.peer.conflict || !row.peer.compatible ? "#e06c5a" : palette.windowText
                opacity: row.peer.bound || row.peer.conflict ? 1.0 : 0.7
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 6

        Label {
            text: "Worlds"
            font.bold: true
        }
        ListView {
            id: world_list
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(Math.max(contentHeight, 44), 150)
            clip: true
            model: dialog.connections.worlds
            delegate: PeerRow {
                required property var modelData
                peer: modelData
                picked: dialog.pickedWorld === modelData.id && modelData.selectable
                // A second click lets go of it
                onClicked: dialog.pickedWorld = dialog.pickedWorld === modelData.id ? "" : modelData.id
            }
            Label {
                anchors.centerIn: parent
                visible: world_list.count === 0
                text: dialog.connections.busy ? "Looking…" : "No World was found"
                opacity: 0.7
            }
        }

        Label {
            text: "Hosts"
            font.bold: true
        }
        ListView {
            id: host_list
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(Math.max(contentHeight, 44), 150)
            clip: true
            model: dialog.connections.hosts
            delegate: PeerRow {
                required property var modelData
                peer: modelData
                pickable: false
            }
            Label {
                anchors.centerIn: parent
                visible: host_list.count === 0
                text: dialog.connections.busy ? "Looking…" : "No host was found"
                opacity: 0.7
            }
        }

        Label {
            text: "The scenario's hosts"
            font.bold: true
        }
        Label {
            visible: dialog.connections.scenarioHosts.length === 0
            text: "Hosts are connected once a scenario is open."
            opacity: 0.7
        }
        Repeater {
            model: dialog.connections.scenarioHosts
            delegate: RowLayout {
                id: slot_row
                required property var modelData
                readonly property var choices: [""].concat(
                    dialog.connections.hosts.filter(host => host.selectable).map(host => host.id))
                Layout.fillWidth: true
                Label {
                    Layout.preferredWidth: 180
                    text: slot_row.modelData.slot
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                }
                ComboBox {
                    Layout.fillWidth: true
                    model: slot_row.choices.map(id => id === "" ? "(none)" : id)
                    currentIndex: Math.max(0, slot_row.choices.indexOf(dialog.pickedHosts[slot_row.modelData.slot] || ""))
                    onActivated: index => dialog.pickHost(slot_row.modelData.slot, slot_row.choices[index])
                }
            }
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(message_text.implicitHeight, 80)
            visible: dialog.connections.messages.length > 0
            Label {
                id: message_text
                width: dialog.availableWidth - 16
                text: dialog.connections.messages.join("\n")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: "#e06c5a"
            }
        }
    }

    footer: RowLayout {
        spacing: 8
        BusyIndicator {
            Layout.leftMargin: 12
            Layout.preferredWidth: 28
            Layout.preferredHeight: 28
            running: dialog.connections.busy
        }
        Label {
            Layout.fillWidth: true
            text: dialog.connections.summary
            textFormat: Text.PlainText
            elide: Text.ElideRight
            opacity: 0.7
        }
        Button {
            text: "Refresh"
            enabled: !dialog.connections.busy
            onClicked: dialog.connections.refresh()
        }
        Button {
            text: "Connect"
            enabled: !dialog.connections.busy
                     && (dialog.pickedWorld !== dialog.connections.world
                         || dialog.connections.scenarioHosts.some(entry => (dialog.pickedHosts[entry.slot] || "") !== entry.host))
            onClicked: dialog.connections.connectTo(dialog.pickedWorld, dialog.pickedHosts)
        }
        Button {
            Layout.rightMargin: 12
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            text: "Close"
            onClicked: dialog.close()
        }
    }
}
