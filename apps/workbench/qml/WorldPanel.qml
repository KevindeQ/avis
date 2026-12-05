import QtQuick
import QtQuick.Controls

// The World panel (12 §6, 12.26): the bound World's connection, catalogue, GPU, run frame, telemetry, the last step's
// timings and the scene stream
ScrollView {
    id: panel

    property var model: WorkbenchRoot.processPanels.world

    contentWidth: availableWidth
    clip: true

    PanelSections {
        width: panel.availableWidth - 16
        x: 8
        sections: panel.model.sections
    }
}
