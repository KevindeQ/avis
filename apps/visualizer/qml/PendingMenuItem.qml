import QtQuick
import QtQuick.Controls

// A menu entry whose backend doesn't exist yet (docs/tasks/12-visualizer.md §12.13): drawn disabled, with a tooltip
// saying when it comes. A disabled item gets no hover, so this one stays enabled for the pointer, looks disabled, and
// does nothing when triggered.
MenuItem {
    id: item

    // Why it can't be used yet
    property string reason: "Comes with Driver support (Part B)"

    opacity: 0.45
    Accessible.description: item.reason

    ToolTip.visible: item.hovered
    ToolTip.delay: 300
    ToolTip.text: item.reason
}
