#ifndef AVIS_VISUALIZER_UI_ENTITY_KEY_H
#define AVIS_VISUALIZER_UI_ENTITY_KEY_H

// Entity ids in QML. An object_id uses all 64 bits (its top byte names its source: the Visualizer's helpers and the
// demo scene's entities are above 2^56), and a QML number is a double, exact only below 2^53. So QML gets and gives
// ids as decimal strings: the selection's `selectedId`, the scene tree's `entityId` role, the inspector's `entityId`.

#include "avis/scene/types.h"

#include <QString>

namespace avis::visualizer::ui
{
    inline QString entity_key(const scene::object_id id)
    {
        return QString::number(id);
    }

    // 0 for anything that isn't a decimal id
    inline scene::object_id entity_from_key(const QString& key)
    {
        bool valid = false;
        const scene::object_id id = key.toULongLong(&valid);
        return valid ? id : 0;
    }
} // namespace avis::visualizer::ui

#endif
