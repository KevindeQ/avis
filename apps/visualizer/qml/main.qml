import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

// The Visualizer's window (12 §6): the menus, the scene tree, the viewport, the inspector, the simulation bar and the
// bottom tabs (Log, Render Debug, Driver). The panels are shown and hidden from View; the window's geometry and the
// panel layout persist with QSettings (12 §8).
ApplicationWindow {
    id: root

    title: "Autonomous Vehicle Visualizer"

    visible: true
    width: 1600
    height: 900
    minimumWidth: 640
    minimumHeight: 400

    readonly property QtObject camera: VisualizerDriver.camera
    readonly property QtObject selection: VisualizerDriver.selection
    readonly property QtObject view: VisualizerDriver.view

    // What the menus' pending entries say (12.13: disabled, with a tooltip saying when they come)
    readonly property string partB: "Comes with Driver support (Part B)"
    readonly property string later: "Not available yet"

    // The entity categories (scene::entity_category) the View menu toggles
    readonly property var categories: [
        { name: "Vehicles", value: 1 },
        { name: "Sensors", value: 2 },
        { name: "Objects", value: 3 },
        { name: "Geometry", value: 4 },
        { name: "Groups", value: 0 }
    ]

    // Set when graphics fail to start, which happens once Qt's scene graph is up (12 §3.2)
    readonly property string startupError: VisualizerDriver.startupError

    onStartupErrorChanged: {
        if (root.startupError !== "") {
            startup_error_dialog.open()
        }
    }

    // Window geometry is per-user UI state, kept with QSettings (12 §8). Restored when the window is created, saved
    // when it closes. A maximised window keeps the normal geometry it had before, so un-maximising after a restart goes
    // back to it.
    Settings {
        id: window_settings

        category: "window"

        property int x: 0
        property int y: 0
        property int width: 0 // 0 = never saved
        property int height: 0
        property bool maximized: false
    }

    // The panel layout: which panels are shown (saved as they change), the splitters and the bottom tab (saved when
    // the window closes)
    Settings {
        id: layout_settings

        category: "layout"

        property bool sceneTree: true
        property bool inspector: true
        property bool simulationBar: true
        property bool bottomPanel: true
        property int bottomTab: 0
        property bool statisticsOverlay: false
        property var panels // SplitView.saveState() of the side panels and the viewport
        property var bottom // the same for the top area and the bottom tabs
    }

    onClosing: {
        window_settings.maximized = root.visibility === Window.Maximized
        if (!window_settings.maximized && root.visibility !== Window.Minimized) {
            window_settings.x = root.x
            window_settings.y = root.y
            window_settings.width = root.width
            window_settings.height = root.height
        }
        layout_settings.panels = panel_split.saveState()
        layout_settings.bottom = bottom_split.saveState()
        layout_settings.bottomTab = bottom_tabs.currentIndex
    }

    // ---- menus (12 §6) ----

    menuBar: MenuBar {
        Menu {
            title: "&File"

            PendingMenuItem { text: "&New"; reason: root.partB }
            PendingMenuItem { text: "&Open…"; reason: root.partB }
            PendingMenuItem { text: "&Save"; reason: root.partB }
            PendingMenuItem { text: "Save &As…"; reason: root.partB }
            Menu {
                title: "&Recent"
                PendingMenuItem { text: "No recent scenarios"; reason: root.partB }
            }
            MenuSeparator {}
            Menu {
                title: "S&creenshot"
                PendingMenuItem { text: "&Viewport (F12)"; reason: root.later }
                PendingMenuItem { text: "&Custom Resolution… (Shift+F12)"; reason: root.later }
                PendingMenuItem { text: "&Window with UI (Ctrl+F12)"; reason: root.later }
            }
            MenuSeparator {}
            Action {
                text: "E&xit"
                shortcut: StandardKey.Quit
                onTriggered: root.close()
            }
        }

        Menu {
            title: "&Edit"

            PendingMenuItem { text: "&Undo"; reason: root.partB }
            PendingMenuItem { text: "&Redo"; reason: root.partB }
            MenuSeparator {}
            PendingMenuItem { text: "&Scenario Settings…"; reason: root.partB }
        }

        Menu {
            title: "&Simulation"

            PendingMenuItem { text: "&Connect Driver…"; reason: root.partB }
            MenuSeparator {}
            PendingMenuItem { text: "&Start"; reason: root.partB }
            PendingMenuItem { text: "&Pause"; reason: root.partB }
            PendingMenuItem { text: "S&tep"; reason: root.partB }
            PendingMenuItem { text: "St&op"; reason: root.partB }
            MenuSeparator {}
            Action {
                // A presentation command (12 §4.1): every Driver entity goes, the helpers stay
                text: "&Reset"
                onTriggered: root.view.resetScene()
            }
            Menu {
                id: speed_menu
                title: "Spee&d"
                Instantiator {
                    model: ["0.1x", "0.25x", "0.5x", "1x", "2x", "4x", "10x", "max"]
                    delegate: PendingMenuItem {
                        required property string modelData
                        text: modelData
                        reason: root.partB
                    }
                    onObjectAdded: (index, object) => speed_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => speed_menu.removeItem(object)
                }
            }
        }

        Menu {
            title: "&View"

            Menu {
                title: "&Panels"
                Action {
                    text: "&Scene Tree"
                    checkable: true
                    checked: layout_settings.sceneTree
                    onToggled: layout_settings.sceneTree = checked
                }
                Action {
                    text: "&Inspector"
                    checkable: true
                    checked: layout_settings.inspector
                    onToggled: layout_settings.inspector = checked
                }
                Action {
                    text: "Simulation &Bar"
                    checkable: true
                    checked: layout_settings.simulationBar
                    onToggled: layout_settings.simulationBar = checked
                }
                Action {
                    text: "Bottom &Tabs"
                    checkable: true
                    checked: layout_settings.bottomPanel
                    onToggled: layout_settings.bottomPanel = checked
                }
            }

            Menu {
                title: "&Camera"
                ActionGroup {
                    id: camera_modes
                }
                Action {
                    id: follow_action
                    text: "&Follow"
                    checkable: true
                    checked: root.camera.following
                    ActionGroup.group: camera_modes
                    onTriggered: root.camera.following = true
                }
                Action {
                    id: free_fly_action
                    text: "F&ree Fly"
                    checkable: true
                    checked: !root.camera.following
                    ActionGroup.group: camera_modes
                    onTriggered: root.camera.following = false
                }
                // The viewport switches modes too (an RMB drag, losing the target): the checks follow
                Connections {
                    target: root.camera
                    function onMode_changed() {
                        follow_action.checked = root.camera.following
                        free_fly_action.checked = !root.camera.following
                    }
                }
            }

            Action {
                text: "&Frame Selection"
                shortcut: "F"
                enabled: root.selection.hasSelection
                onTriggered: root.camera.frame_selection()
            }

            MenuSeparator {}

            Action {
                text: "&Grid"
                checkable: true
                checked: root.view.grid
                onToggled: root.view.grid = checked
            }
            Action {
                text: "&Axes Gizmo"
                checkable: true
                checked: root.view.axes
                onToggled: root.view.axes = checked
            }

            MenuSeparator {}

            Menu {
                id: visibility_menu
                title: "&Visibility"
                Instantiator {
                    model: root.categories
                    delegate: MenuItem {
                        required property var modelData
                        text: modelData.name
                        checkable: true
                        checked: root.view.categoryVisible(modelData.value)
                        onToggled: root.view.setCategoryVisible(modelData.value, checked)
                    }
                    onObjectAdded: (index, object) => visibility_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => visibility_menu.removeItem(object)
                }
            }
            Menu {
                id: labels_menu
                title: "&Labels"
                Instantiator {
                    model: root.categories.slice(0, 4)
                    delegate: MenuItem {
                        required property var modelData
                        text: modelData.name
                        checkable: true
                        checked: root.view.labels(modelData.value)
                        onToggled: root.view.setLabels(modelData.value, checked)
                    }
                    onObjectAdded: (index, object) => labels_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => labels_menu.removeItem(object)
                }
            }
            Menu {
                id: trails_menu
                title: "&Trails"
                Instantiator {
                    model: root.categories.slice(0, 4)
                    delegate: MenuItem {
                        required property var modelData
                        text: modelData.name
                        checkable: true
                        checked: root.view.trails(modelData.value)
                        onToggled: root.view.setTrails(modelData.value, checked)
                    }
                    onObjectAdded: (index, object) => trails_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => trails_menu.removeItem(object)
                }
            }
            Action {
                text: "&Stale Entities"
                checkable: true
                checked: root.view.staleness
                onToggled: root.view.staleness = checked
            }
        }

        Menu {
            title: "&Render"

            PendingMenuItem { text: "&Debug View"; reason: root.later }
            MenuSeparator {}
            PendingMenuItem { text: "&Ambient Occlusion"; reason: root.later }
            PendingMenuItem { text: "&TAA"; reason: root.later }
            PendingMenuItem { text: "&Shadows"; reason: root.later }
            Menu {
                title: "T&onemapper"
                PendingMenuItem { text: "ACES"; reason: root.later }
                PendingMenuItem { text: "AgX"; reason: root.later }
            }
            PendingMenuItem { text: "&Exposure…"; reason: root.later }
            MenuSeparator {}
            Action {
                // 08 §8.5: the scene statistics, the geometry budget's reduction and the GPU timings
                text: "Statistics &Overlay"
                checkable: true
                checked: layout_settings.statisticsOverlay
                onToggled: layout_settings.statisticsOverlay = checked
            }
        }

        Menu {
            title: "&Help"

            Action {
                text: "&About"
                onTriggered: about_dialog.open()
            }
            Action {
                text: "Open &Logs Folder"
                onTriggered: VisualizerDriver.openLogFolder()
            }
        }
    }

    // ---- panels ----

    SplitView {
        id: bottom_split

        anchors.fill: parent
        orientation: Qt.Vertical

        ColumnLayout {
            SplitView.fillHeight: true
            SplitView.minimumHeight: 200
            spacing: 0

            SplitView {
                id: panel_split

                Layout.fillWidth: true
                Layout.fillHeight: true
                orientation: Qt.Horizontal

                SceneTree {
                    visible: layout_settings.sceneTree
                    SplitView.preferredWidth: 280
                    SplitView.minimumWidth: 160
                }

                Item {
                    SplitView.fillWidth: true
                    SplitView.minimumWidth: 200

                    Viewport {
                        id: viewport
                        anchors.fill: parent
                    }

                    StatisticsOverlay {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.margins: 8
                        visible: layout_settings.statisticsOverlay
                    }
                }

                Inspector {
                    visible: layout_settings.inspector
                    SplitView.preferredWidth: 320
                    SplitView.minimumWidth: 160
                }
            }

            SimulationBar {
                Layout.fillWidth: true
                visible: layout_settings.simulationBar
            }
        }

        ColumnLayout {
            visible: layout_settings.bottomPanel
            SplitView.preferredHeight: 220
            SplitView.minimumHeight: 80
            spacing: 0

            TabBar {
                id: bottom_tabs
                Layout.fillWidth: true

                TabButton { text: "Log" }
                TabButton { text: "Render Debug" }
                TabButton { text: "Driver" }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: bottom_tabs.currentIndex

                LogPanel {}

                PanelPlaceholder {
                    text: "The render graph's passes and resources, and the debug view, come with a later task (12.15)."
                }

                PanelPlaceholder {
                    text: "No Driver: the Visualizer shows a local scene. The Driver's connection, plug-ins and timings come with Part B."
                }
            }
        }
    }

    // ---- dialogs ----

    MessageDialog {
        id: about_dialog

        title: "About the Visualizer"
        text: "Autonomous Vehicle Visualizer"
        informativeText: "Avis, iteration 1. The log is " + VisualizerDriver.logFile
        buttons: MessageDialog.Ok
    }

    // A startup error (12 §7, 12a §5): shown modally, then the Visualizer exits
    MessageDialog {
        id: startup_error_dialog

        title: "The Visualizer could not start"
        text: root.startupError
        informativeText: "The log has the details: " + VisualizerDriver.logFile
        buttons: MessageDialog.Ok
        modality: Qt.ApplicationModal

        onAccepted: Qt.exit(1)
        onRejected: Qt.exit(1)
    }

    Component.onCompleted: {
        if (window_settings.width > 0 && window_settings.height > 0) {
            root.x = window_settings.x
            root.y = window_settings.y
            root.width = window_settings.width
            root.height = window_settings.height
        }
        if (window_settings.maximized) {
            root.showMaximized()
        }
        if (layout_settings.panels) {
            panel_split.restoreState(layout_settings.panels)
        }
        if (layout_settings.bottom) {
            bottom_split.restoreState(layout_settings.bottom)
        }
        bottom_tabs.currentIndex = layout_settings.bottomTab
        if (root.startupError !== "") {
            startup_error_dialog.open()
        }
    }
}
