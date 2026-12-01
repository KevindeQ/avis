import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The scene tree (12 §6): every entity the Driver created and the Workbench's own helpers, with a category badge, a
// stale marker (08 §8.4) and a visibility toggle. Labels and trails aren't in it. Clicking a row selects its entity,
// a double-click frames it, and a selection made elsewhere (a pick in the viewport) expands the row's parents and
// scrolls to it. Large groups show 500 children and fetch the next 500 when the list reaches their end.
Pane {
    id: panel

    readonly property QtObject tree: WorkbenchRoot.sceneTree
    readonly property QtObject filter: WorkbenchRoot.sceneTreeFilter
    readonly property QtObject selection: WorkbenchRoot.selection
    readonly property QtObject camera: WorkbenchRoot.camera

    // By scene::entity_category: group, vehicle, actor, sensor, object, geometry, route, world_tile, helper
    readonly property var badges: ["Gr", "V", "A", "S", "O", "Ge", "R", "T", "H"]
    readonly property var badgeColors: [
        "#7c8594", "#2f7ae5", "#c94f4f", "#9b59d0", "#e08a1e", "#1f9d74", "#3aa0a8", "#8a7a5c", "#5f6b7a"
    ]

    padding: 4

    // Shows the selected entity's row: its parents expanded, scrolled into view
    function reveal() {
        if (!panel.selection.hasSelection) {
            return
        }
        const index = panel.filter.indexOf(panel.selection.selectedId)
        if (!index.valid) {
            return
        }
        tree_view.expandToIndex(index)
        tree_view.forceLayout()
        const row = tree_view.rowAtIndex(index)
        if (row >= 0) {
            tree_view.positionViewAtRow(row, TableView.Contain)
        }
    }

    Connections {
        target: panel.selection
        function onSelection_changed() {
            Qt.callLater(panel.reveal)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Label {
                text: "Scene Tree"
                font.bold: true
            }

            Item {
                Layout.fillWidth: true
            }

            Label {
                text: panel.tree.entityCount + (panel.tree.entityCount === 1 ? " entity" : " entities")
                opacity: 0.7
            }
        }

        TextField {
            Layout.fillWidth: true
            placeholderText: "Search by name"
            selectByMouse: true
            onTextChanged: panel.filter.text = text
        }

        TreeView {
            id: tree_view

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.filter
            boundsBehavior: Flickable.StopAtBounds
            columnWidthProvider: () => tree_view.width

            ScrollBar.vertical: ScrollBar {
                id: tree_scroll
                visible: size < 1.0
            }

            delegate: Item {
                id: entry

                required property TreeView treeView
                required property bool expanded
                required property bool hasChildren
                required property int depth
                required property int row
                required property int column

                required property string entityId // decimal: ids don't fit a QML number
                required property string name
                required property int category
                required property string categoryName
                required property bool entityVisible
                required property bool stale
                required property bool more

                readonly property bool selected: entry.entityId === panel.selection.selectedId

                implicitWidth: tree_view.width
                implicitHeight: 24

                // The last row shown of a large group: fetch its next page
                function fetchMore() {
                    if (!entry.more) {
                        return
                    }
                    const model = entry.treeView.model
                    const parent = model.parent(entry.treeView.index(entry.row, entry.column))
                    if (model.canFetchMore(parent)) {
                        model.fetchMore(parent)
                    }
                }

                onMoreChanged: Qt.callLater(entry.fetchMore)
                Component.onCompleted: Qt.callLater(entry.fetchMore)

                Rectangle {
                    anchors.fill: parent
                    color: entry.selected ? palette.highlight : (hover.hovered ? palette.midlight : "transparent")
                    opacity: entry.selected ? 0.6 : 0.5
                }

                HoverHandler {
                    id: hover
                }

                // Left of the name, up to the arrow: a click expands or collapses; elsewhere it selects
                readonly property real arrowRight: row_layout.anchors.leftMargin + 16

                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    onTapped: point => {
                        if (entry.hasChildren && point.position.x < entry.arrowRight) {
                            entry.treeView.toggleExpanded(entry.row)
                        } else {
                            panel.selection.selectId(entry.entityId)
                        }
                    }
                    onDoubleTapped: point => {
                        if (point.position.x < entry.arrowRight) {
                            return
                        }
                        panel.selection.selectId(entry.entityId)
                        panel.camera.frame_selection()
                    }
                }

                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: {
                        panel.selection.selectId(entry.entityId)
                        context_menu.show(entry.entityId, entry.entityVisible)
                    }
                }

                RowLayout {
                    id: row_layout

                    anchors.fill: parent
                    anchors.leftMargin: 2 + entry.depth * 14
                    anchors.rightMargin: 4 + (tree_scroll.visible ? tree_scroll.width : 0)
                    spacing: 4

                    Label {
                        Layout.preferredWidth: 14
                        horizontalAlignment: Text.AlignHCenter
                        text: entry.hasChildren ? (entry.expanded ? "▾" : "▸") : ""
                        opacity: 0.8
                    }

                    Rectangle {
                        Layout.preferredWidth: 20
                        Layout.preferredHeight: 16
                        radius: 3
                        color: panel.badgeColors[entry.category] ?? "#5f6b7a"

                        Label {
                            anchors.centerIn: parent
                            text: panel.badges[entry.category] ?? "?"
                            color: "white"
                            font.pixelSize: 10
                            font.bold: true
                        }

                        HoverHandler {
                            id: badge_hover
                        }

                        ToolTip.visible: badge_hover.hovered
                        ToolTip.delay: 600
                        ToolTip.text: entry.categoryName
                    }

                    Label {
                        Layout.fillWidth: true
                        text: entry.name
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        opacity: entry.entityVisible ? 1.0 : 0.45
                    }

                    // 08 §8.4: no update for longer than representation.stale.after_seconds
                    Label {
                        visible: entry.stale
                        text: "stale"
                        color: "#e08a1e"
                        font.pixelSize: 10

                        HoverHandler {
                            id: stale_hover
                        }

                        ToolTip.visible: stale_hover.hovered
                        ToolTip.delay: 600
                        ToolTip.text: "No update from the Driver for a while: drawn dimmed"
                    }

                    CheckBox {
                        Layout.preferredHeight: 20
                        padding: 0
                        checked: entry.entityVisible
                        onToggled: panel.tree.setEntityVisible(entry.entityId, checked)
                        focusPolicy: Qt.NoFocus

                        ToolTip.visible: hovered
                        ToolTip.delay: 600
                        ToolTip.text: checked ? "Shown: click to hide it" : "Hidden: click to show it"
                    }
                }
            }
        }
    }

    Menu {
        id: context_menu

        property string entityId

        function show(id, visible) {
            context_menu.entityId = id
            trail_item.checked = panel.tree.trailShown(id)
            visible_item.checked = visible
            context_menu.popup()
        }

        MenuItem {
            text: "&Frame Selection"
            onTriggered: {
                panel.selection.selectId(context_menu.entityId)
                panel.camera.frame_selection()
            }
        }
        MenuItem {
            id: trail_item
            text: "Show &Trail"
            checkable: true
            onToggled: panel.tree.setTrailShown(context_menu.entityId, checked)
        }
        MenuItem {
            id: visible_item
            text: "&Visible"
            checkable: true
            onToggled: panel.tree.setEntityVisible(context_menu.entityId, checked)
        }
    }
}
