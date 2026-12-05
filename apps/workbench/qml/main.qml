import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

// The Workbench's window (12 §6): the menus, the scene tree, the viewport, the inspector, the simulation bar and the
// bottom tabs (Log, Plots, Run, Problems, Render Debug, World, a tab per host). The panels are shown and hidden from View; the window's geometry and the
// panel layout persist with QSettings (12 §8), the menus' choices in workbench.yaml (the controller writes them). The
// fatal errors have a native dialog, shown by the controller; the banner over the viewport is the non-modal one (12 §7).
ApplicationWindow {
    id: root

    title: "Autonomous Vehicle Workbench"

    visible: true
    width: 1600
    height: 900
    minimumWidth: 640
    minimumHeight: 400

    readonly property QtObject camera: WorkbenchRoot.camera
    readonly property QtObject selection: WorkbenchRoot.selection
    readonly property QtObject view: WorkbenchRoot.view
    readonly property QtObject renderDebug: WorkbenchRoot.renderDebug
    readonly property QtObject renderOptions: WorkbenchRoot.renderOptions
    readonly property QtObject screenshots: WorkbenchRoot.screenshots
    readonly property QtObject settings: WorkbenchRoot.settings
    readonly property QtObject errors: WorkbenchRoot.errors
    readonly property QtObject layers: WorkbenchRoot.layers

    // What the menus' pending entries say (12.13: disabled, with a tooltip saying when they come)
    readonly property string partB: "Comes with Driver support (Part B)"

    // The entity categories (scene::entity_category) the View menu toggles
    readonly property var categories: [
        { name: "Vehicles", value: 1 },
        { name: "Actors", value: 2 },
        { name: "Sensors", value: 3 },
        { name: "Objects", value: 4 },
        { name: "Geometry", value: 5 },
        { name: "Routes", value: 6 },
        { name: "World Tiles", value: 7 },
        { name: "Groups", value: 0 }
    ]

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
        property bool timeline: true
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

            // The open run (04 §2.7, 12.25); New and Open ask first when the run has unsaved edits
            Action {
                text: "&New"
                shortcut: StandardKey.New
                onTriggered: root.unlessDirty(() => WorkbenchRoot.runEditor.newRun())
            }
            Action {
                text: "&Open…"
                shortcut: StandardKey.Open
                onTriggered: root.unlessDirty(() => open_dialog.open())
            }
            Action {
                text: "&Save"
                shortcut: StandardKey.Save
                onTriggered: WorkbenchRoot.runEditor.scenarioPath === "" ? save_as_dialog.open()
                                                                         : WorkbenchRoot.runEditor.save()
            }
            Action {
                // The current tab's file
                text: "Save &As…"
                shortcut: StandardKey.SaveAs
                onTriggered: save_as_dialog.open()
            }
            Action {
                text: "&Export Run…"
                onTriggered: export_dialog.open()
            }
            Action {
                text: "Re&vert"
                enabled: WorkbenchRoot.runEditor.scenarioPath !== ""
                onTriggered: WorkbenchRoot.runEditor.revertRun()
            }
            Menu {
                id: recent_menu
                title: "&Recent"

                // ui.recent_files (12 §8), most recent first
                Instantiator {
                    model: root.settings.recentFiles
                    delegate: MenuItem {
                        required property int index
                        required property string modelData
                        text: (index < 9 ? "&" + (index + 1) + " " : "10 ") + modelData
                        onTriggered: root.unlessDirty(() => WorkbenchRoot.runEditor.openPath(modelData))
                    }
                    onObjectAdded: (index, object) => recent_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => recent_menu.removeItem(object)
                }
                MenuItem {
                    text: "No recent scenarios"
                    enabled: false
                    visible: root.settings.recentFiles.length === 0
                    height: visible ? implicitHeight : 0
                }
                MenuSeparator {
                    visible: root.settings.recentFiles.length > 0
                    height: visible ? implicitHeight : 0
                }
                Action {
                    text: "&Clear Recent Files"
                    enabled: root.settings.recentFiles.length > 0
                    onTriggered: root.settings.clearRecentFiles()
                }
            }
            MenuSeparator {}
            Menu {
                title: "S&creenshot"
                Action {
                    id: viewport_screenshot_action
                    text: "&Viewport"
                    shortcut: "F12"
                    onTriggered: root.screenshots.captureViewport()
                }
                Action {
                    id: custom_screenshot_action
                    text: "&Custom Resolution…"
                    shortcut: "Shift+F12"
                    onTriggered: screenshot_dialog.open()
                }
                Action {
                    id: window_screenshot_action
                    text: "&Window with UI"
                    shortcut: "Ctrl+F12"
                    onTriggered: root.screenshots.captureWindow()
                }
                MenuSeparator {}
                Action {
                    // The viewport's screenshots include the debug blit (12 §6.3); kept in workbench.yaml
                    text: "&Include Debug View"
                    checkable: true
                    checked: root.screenshots.includeDebugView
                    onToggled: root.screenshots.includeDebugView = checked
                }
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

            // The run editor's one undo stack, across its tabs (04 §2.7)
            Action {
                text: WorkbenchRoot.runEditor.canUndo ? "&Undo " + WorkbenchRoot.runEditor.undoText : "&Undo"
                shortcut: StandardKey.Undo
                enabled: WorkbenchRoot.runEditor.canUndo
                onTriggered: WorkbenchRoot.runEditor.undo()
            }
            Action {
                text: WorkbenchRoot.runEditor.canRedo ? "&Redo " + WorkbenchRoot.runEditor.redoText : "&Redo"
                shortcut: StandardKey.Redo
                enabled: WorkbenchRoot.runEditor.canRedo
                onTriggered: WorkbenchRoot.runEditor.redo()
            }
            MenuSeparator {}
            Action {
                text: "&Run Editor"
                onTriggered: root.showBottomTab(2)
            }
        }

        Menu {
            title: "&Simulation"

            Action {
                // 12 §6.2: the Worlds and hosts scouting finds
                text: "&Connect…"
                onTriggered: connect_dialog.open()
            }
            Action {
                // 12 §13: the World and the Driver Host workbench.yaml's local_processes names, started and bound
                text: "Start &Local Processes"
                enabled: WorkbenchRoot.simulationStatus.canStart
                onTriggered: WorkbenchRoot.startLocalProcesses()
            }
            MenuSeparator {}
            // The clock's commands (03 §3); the bar has the same
            Action {
                text: "&Start"
                enabled: WorkbenchRoot.simulationStatus.canStart
                onTriggered: WorkbenchRoot.startSimulation()
            }
            Action {
                text: WorkbenchRoot.simulationStatus.canResume ? "&Resume" : "&Pause"
                enabled: WorkbenchRoot.simulationStatus.canPause || WorkbenchRoot.simulationStatus.canResume
                onTriggered: WorkbenchRoot.simulationStatus.canPause ? WorkbenchRoot.pauseSimulation()
                                                                     : WorkbenchRoot.resumeSimulation()
            }
            Action {
                text: "S&tep"
                enabled: WorkbenchRoot.simulationStatus.canStep
                onTriggered: WorkbenchRoot.stepSimulation()
            }
            Action {
                text: "St&op"
                enabled: WorkbenchRoot.simulationStatus.canStop
                onTriggered: WorkbenchRoot.stopSimulation()
            }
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
                    delegate: MenuItem {
                        required property string modelData
                        text: modelData
                        onTriggered: WorkbenchRoot.setSimulationSpeed(modelData)
                    }
                    onObjectAdded: (index, object) => speed_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => speed_menu.removeItem(object)
                }
            }
            Menu {
                // 03 §5.3: the marker kinds that pause a run when committed (workbench.yaml's inspection.pause_on;
                // a scenario's visualization.pause_on replaces them for its run)
                id: pause_on_menu
                title: "Pause &On"
                Instantiator {
                    model: WorkbenchRoot.markerKinds
                    delegate: MenuItem {
                        required property string modelData
                        text: modelData
                        checkable: true
                        checked: WorkbenchRoot.pauseOn.indexOf(modelData) >= 0
                        onTriggered: WorkbenchRoot.setPauseOn(modelData, checked)
                    }
                    onObjectAdded: (index, object) => pause_on_menu.insertItem(index, object)
                    onObjectRemoved: (index, object) => pause_on_menu.removeItem(object)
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
                    text: "Time&line"
                    checkable: true
                    checked: layout_settings.timeline
                    onToggled: layout_settings.timeline = checked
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
                    model: root.categories.slice(0, 5)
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
                    model: root.categories.slice(0, 5)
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

            // The world mesh (12 §12): its LOD bias, and what was invented or differs (filled and changed faces, the
            // actors' height offsets)
            Menu {
                id: tiles_menu
                title: "&World Tiles"
                Action {
                    text: "&Debug Colouring"
                    checkable: true
                    checked: root.view.tileDebugColouring
                    onToggled: root.view.tileDebugColouring = checked
                }
                MenuSeparator {}
                Instantiator {
                    model: [{ name: "Finest (+3)", bias: 3 }, { name: "Finer (+2)", bias: 2 }, { name: "Fine (+1)", bias: 1 },
                        { name: "By Screen Size", bias: 0 }, { name: "Coarse (−1)", bias: -1 },
                        { name: "Coarser (−2)", bias: -2 }, { name: "Coarsest (−3)", bias: -3 }]
                    delegate: MenuItem {
                        required property var modelData
                        text: "LOD: " + modelData.name
                        checkable: true
                        checked: root.view.tileLodBias === modelData.bias
                        onTriggered: root.view.tileLodBias = modelData.bias
                    }
                    onObjectAdded: (index, object) => tiles_menu.insertItem(index + 2, object)
                    onObjectRemoved: (index, object) => tiles_menu.removeItem(object)
                }
            }

            // Each host's debug layers (12 §11.2), grouped by their prefix: a group or host row turns all its layers
            // on or off, and one partly on reads "(some)"
            Menu {
                id: layers_menu
                title: "Debug &Layers"
                MenuItem {
                    text: "No layers yet"
                    enabled: false
                    visible: root.layers.count === 0
                    height: visible ? implicitHeight : 0
                }
                Instantiator {
                    model: root.layers
                    delegate: MenuItem {
                        required property int index
                        required property string name
                        required property string path
                        required property string kind
                        required property int depth
                        required property bool allOn
                        required property bool someOn
                        text: "    ".repeat(depth) + name + (someOn ? "  (some)" : "")
                        font.bold: kind === "host"
                        checkable: true
                        // The row's state, not the click's: a group turned on shows on once its layers are
                        Binding on checked { value: allOn }
                        onToggled: root.layers.setChecked(index, checked)
                        ToolTip.visible: hovered && path.length > 0
                        ToolTip.delay: 500
                        ToolTip.text: path
                    }
                    onObjectAdded: (index, object) => layers_menu.insertItem(index + 1, object)
                    onObjectRemoved: (index, object) => layers_menu.removeItem(object)
                }
            }
        }

        Menu {
            title: "&Render"

            Action {
                // The debug blit of the Render Debug panel's resource (11 §11); without one, opens the panel
                text: "&Debug View"
                checkable: true
                checked: root.renderDebug.shown
                onTriggered: {
                    if (root.renderDebug.hasSelection) {
                        root.renderDebug.shown = checked
                    } else {
                        checked = false
                        layout_settings.bottomPanel = true
                        bottom_tabs.currentIndex = 2 // Render Debug
                    }
                }
            }
            MenuSeparator {}
            // Render settings in the frame loop's latest-value block (12 §4.1): the next frame applies them
            Action {
                text: "&Ambient Occlusion"
                checkable: true
                checked: root.renderOptions.ambientOcclusion
                onToggled: root.renderOptions.ambientOcclusion = checked
            }
            Action {
                text: "&TAA"
                checkable: true
                checked: root.renderOptions.taa
                onToggled: root.renderOptions.taa = checked
            }
            Action {
                text: "&Shadows"
                checkable: true
                checked: root.renderOptions.shadows
                onToggled: root.renderOptions.shadows = checked
            }
            Menu {
                title: "T&onemapper"
                ActionGroup {
                    id: tonemappers
                }
                Action {
                    text: "ACES"
                    checkable: true
                    checked: root.renderOptions.tonemapper === 0
                    ActionGroup.group: tonemappers
                    onTriggered: root.renderOptions.tonemapper = 0
                }
                Action {
                    text: "AgX"
                    checkable: true
                    checked: root.renderOptions.tonemapper === 1
                    ActionGroup.group: tonemappers
                    onTriggered: root.renderOptions.tonemapper = 1
                }
            }
            Action {
                text: "&Exposure…"
                onTriggered: exposure_dialog.open()
            }
            MenuSeparator {}
            Action {
                // 08 §8.5: the scene statistics, the geometry budget's reduction and the GPU timings
                text: "Statistics &Overlay"
                checkable: true
                checked: layout_settings.statisticsOverlay
                onToggled: layout_settings.statisticsOverlay = checked
            }
        }

        // Debug builds only (removed in Component.onCompleted otherwise): the error paths of 12 §7, by hand
        Menu {
            id: debug_menu
            title: "&Debug"

            Action {
                // ID3D12Device5::RemoveDevice through the RHI: the fatal dialog, then a controlled exit
                text: "&Remove Graphics Device"
                onTriggered: WorkbenchRoot.removeGraphicsDevice()
            }
            Action {
                text: "Show Test &Banner"
                onTriggered: WorkbenchRoot.showTestBanner()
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
                onTriggered: WorkbenchRoot.openLogFolder()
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
                    id: viewport_area

                    SplitView.fillWidth: true
                    SplitView.minimumWidth: 200

                    Viewport {
                        id: viewport
                        anchors.fill: parent
                    }

                    // The viewport's context menu, on a right click that doesn't drag (12 §11.1, 12.28): a one-shot
                    // capture from the camera, and the sensor check of a host's lidar against the recorded frame
                    Connections {
                        target: root.camera
                        function onContext_menu_requested(x, y) { viewport_menu.popup(viewport, x, y) }
                    }
                    Menu {
                        id: viewport_menu

                        Menu {
                            id: capture_menu
                            title: "&Capture"
                            enabled: WorkbenchRoot.processPanels.lidarModels.length > 0

                            Instantiator {
                                model: WorkbenchRoot.processPanels.lidarModels
                                delegate: MenuItem {
                                    required property string modelData
                                    text: modelData
                                    onTriggered: WorkbenchRoot.processPanels.captureLidar(modelData)
                                }
                                onObjectAdded: (index, object) => capture_menu.insertItem(index, object)
                                onObjectRemoved: (index, object) => capture_menu.removeItem(object)
                            }
                        }
                        Menu {
                            id: check_menu
                            title: "Check Sensors at &Recorded Frame"
                            enabled: WorkbenchRoot.processPanels.checkableLidars.length > 0
                                     || WorkbenchRoot.processPanels.checkedLidar !== ""

                            Instantiator {
                                model: WorkbenchRoot.processPanels.checkableLidars
                                delegate: MenuItem {
                                    required property var modelData
                                    text: modelData.label
                                    checkable: true
                                    checked: WorkbenchRoot.processPanels.checkedLidar
                                             === modelData.host + "/" + modelData.sensor
                                    onTriggered: WorkbenchRoot.processPanels.checkSensor(modelData.host,
                                                                                         modelData.sensor)
                                }
                                onObjectAdded: (index, object) => check_menu.insertItem(index, object)
                                onObjectRemoved: (index, object) => check_menu.removeItem(object)
                            }
                            MenuSeparator {}
                            MenuItem {
                                text: "&Off"
                                enabled: WorkbenchRoot.processPanels.checkedLidar !== ""
                                onTriggered: WorkbenchRoot.processPanels.checkSensor("", "")
                            }
                        }
                    }

                    // The pixel inspector (11 §11): Alt + hover reads the debug view's texel under the cursor, in the
                    // viewport's device pixels
                    HoverHandler {
                        id: inspector_hover

                        acceptedModifiers: Qt.AltModifier
                        enabled: root.renderDebug.shown
                        onPointChanged: {
                            if (inspector_hover.hovered && viewport.width > 0) {
                                const ratio = viewport.effectiveColorBufferSize.width / viewport.width
                                root.renderDebug.inspect(inspector_hover.point.position.x * ratio,
                                                         inspector_hover.point.position.y * ratio)
                            }
                        }
                    }

                    Label {
                        x: Math.min(inspector_hover.point.position.x + 16, viewport_area.width - width - 4)
                        y: Math.min(inspector_hover.point.position.y + 16, viewport_area.height - height - 4)
                        visible: inspector_hover.hovered && root.renderDebug.inspectedValue !== ""
                        text: root.renderDebug.inspectedValue
                        textFormat: Text.PlainText
                        font.family: "Consolas"
                        color: "white"
                        padding: 4
                        background: Rectangle {
                            color: Qt.rgba(0, 0, 0, 0.75)
                            radius: 3
                        }
                    }

                    StatisticsOverlay {
                        anchors.left: parent.left
                        anchors.top: banner.visible ? banner.bottom : parent.top
                        anchors.margins: 8
                        visible: layout_settings.statisticsOverlay
                    }

                    // Errors the Workbench goes on after, with their actions (12 §7)
                    Banner {
                        id: banner
                        errors: root.errors
                        anchors.left: parent.left
                        anchors.right: screenshot_button.left
                        anchors.top: parent.top
                        anchors.margins: 6
                    }

                    // Screenshots from over the viewport (12 §6.3)
                    ToolButton {
                        id: screenshot_button
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: 6
                        text: "Screenshot ▾"
                        opacity: hovered || screenshot_menu.visible ? 1.0 : 0.7
                        onClicked: screenshot_menu.popup(screenshot_button, 0, screenshot_button.height)

                        Menu {
                            id: screenshot_menu
                            MenuItem { action: viewport_screenshot_action; text: "Viewport (F12)" }
                            MenuItem { action: custom_screenshot_action; text: "Custom Resolution… (Shift+F12)" }
                            MenuItem { action: window_screenshot_action; text: "Window with UI (Ctrl+F12)" }
                        }
                    }

                    Toast {
                        id: toast
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 16
                        onOpenRequested: path => root.screenshots.openFile(path)
                        onShowInFolderRequested: path => root.screenshots.showInFolder(path)
                    }

                    Connections {
                        target: root.screenshots
                        function onToast_requested(message, path, failed) {
                            toast.show(message, path, failed)
                        }
                    }
                }

                Inspector {
                    visible: layout_settings.inspector
                    SplitView.preferredWidth: 320
                    SplitView.minimumWidth: 160
                }
            }

            // The run's markers (12 §11.4); a click filters the Log tab to the marker's step
            Timeline {
                Layout.fillWidth: true
                visible: layout_settings.timeline
                onMarkerClicked: {
                    layout_settings.bottomPanel = true
                    bottom_tabs.currentIndex = 0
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
                TabButton { text: "Plots" }
                TabButton { text: "Run" + (WorkbenchRoot.runEditor.dirty ? " •" : "") }
                TabButton {
                    text: "Problems" + (WorkbenchRoot.problems.errors > 0 ? " (" + WorkbenchRoot.problems.errors + ")" : "")
                }
                TabButton { text: "Render Debug" }
                TabButton { text: WorkbenchRoot.processPanels.world.title }
                Repeater {
                    model: WorkbenchRoot.processPanels.hosts
                    TabButton {
                        required property string host
                        required property bool bound
                        text: host + (bound ? "" : " (unbound)")
                    }
                }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: bottom_tabs.currentIndex

                LogPanel {}

                SignalPlots {}

                RunEditor {}

                ProblemsPanel {
                    onProblemChosen: root.showBottomTab(2)
                }

                RenderDebugPanel {}

                WorldPanel {}

                Repeater {
                    model: WorkbenchRoot.processPanels.hosts
                    HostPanel {
                        // The model's roles
                        required host
                        required sections
                        required layers
                    }
                }
            }
        }
    }

    Connections {
        target: WorkbenchRoot.plots
        function onPlot_requested(plot) {
            layout_settings.bottomPanel = true
            bottom_tabs.currentIndex = 1
        }
    }

    // ---- dialogs ----

    ScreenshotDialog {
        id: screenshot_dialog
    }

    ConnectDialog {
        id: connect_dialog
    }

    ExposureDialog {
        id: exposure_dialog
    }

    // ---- the run's files (12.25) ----

    function showBottomTab(index) {
        layout_settings.bottomPanel = true
        bottom_tabs.currentIndex = index
    }

    // Runs `action` now, or once the user agrees to drop the run's unsaved edits
    property var pendingAction: null
    function unlessDirty(action) {
        if (!WorkbenchRoot.runEditor.dirty) {
            action()
            return
        }
        root.pendingAction = action
        discard_dialog.open()
    }

    MessageDialog {
        id: discard_dialog
        title: "Unsaved Changes"
        text: "The run has unsaved changes."
        informativeText: "Discard them?"
        buttons: MessageDialog.Discard | MessageDialog.Cancel
        onAccepted: {
            if (root.pendingAction)
                root.pendingAction()
            root.pendingAction = null
        }
        onButtonClicked: (button, role) => {
            if (button === MessageDialog.Discard && root.pendingAction) {
                root.pendingAction()
            }
            root.pendingAction = null
        }
    }

    FileDialog {
        id: open_dialog
        title: "Open Scenario"
        nameFilters: ["Scenarios (*.yaml *.yml)", "All files (*)"]
        onAccepted: {
            WorkbenchRoot.runEditor.open(selectedFile)
            root.showBottomTab(2)
        }
    }

    FileDialog {
        id: save_as_dialog
        title: "Save " + (WorkbenchRoot.runEditor.tabs[WorkbenchRoot.runEditor.currentTab] || "Scenario") + " As"
        fileMode: FileDialog.SaveFile
        nameFilters: ["YAML (*.yaml *.yml)", "All files (*)"]
        onAccepted: WorkbenchRoot.runEditor.saveAs(selectedFile)
    }

    FolderDialog {
        id: export_dialog
        title: "Export Run Into"
        onAccepted: WorkbenchRoot.runEditor.exportRun(selectedFolder)
    }

    MessageDialog {
        id: about_dialog

        title: "About the Workbench"
        text: "Autonomous Vehicle Workbench"
        informativeText: "Avis, iteration 1. The log is " + WorkbenchRoot.logFile
        buttons: MessageDialog.Ok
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
        if (!WorkbenchRoot.debugBuild) {
            root.menuBar.removeMenu(debug_menu)
        }
    }
}
