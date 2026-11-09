#ifndef AVIS_VISUALIZER_SIMULATION_GUI_SINK_H
#define AVIS_VISUALIZER_SIMULATION_GUI_SINK_H

// The simulation → GUI path (docs/design/12-visualizer.md §4, 08 §7). The simulation thread calls it with value types;
// the Qt side (ui/simulation_bridge) forwards each call to the GUI thread with a queued call, and tests record them.
// Every call comes from the simulation thread and must not block.

#include "representation/scene_representation.h"

#include "avis/scene/bounds.h"
#include "avis/scene/reflection.h"
#include "avis/scene/scene.h"
#include "avis/scene/statistics.h"
#include "avis/scene/types.h"

#include <Eigen/Geometry>

#include <optional>
#include <vector>

namespace avis::visualizer::simulation
{
    // The entity the follow camera chases (12 §5): the selected vehicle, otherwise the primary one
    struct follow_target
    {
        scene::object_id id = 0; // 0 = none
        std::optional<scene::aabb> bounds; // world bounds of what it draws (08 §8.3); none when it draws nothing
        // A drawn instance that moves rigidly with the target, whose interpolated pose the follow camera reads from the
        // snapshot (the target itself when it has a mesh, otherwise its shape's first part; 0 = none), and where the
        // target sits relative to it: world(target)⁻¹ · world(instance)
        scene::object_id pose_instance = 0;
        Eigen::Affine3f target_from_instance = Eigen::Affine3f::Identity();

        friend bool operator==(const follow_target& left, const follow_target& right)
        {
            const bool same_bounds = left.bounds.has_value() == right.bounds.has_value() &&
                                     (!left.bounds || (left.bounds->minimum == right.bounds->minimum &&
                                                       left.bounds->maximum == right.bounds->maximum));
            return left.id == right.id && same_bounds && left.pose_instance == right.pose_instance &&
                   left.target_from_instance.matrix() == right.target_from_instance.matrix();
        }
    };

    class gui_sink
    {
    public:
        virtual ~gui_sink() = default;

        // The scene tree's changes since the last call, after a structural change. Never empty.
        virtual void tree_changed(std::vector<scene::tree_change> changes) = 0;

        // The selected entity, at up to 20 Hz while it changes, or nullopt once the selection is cleared
        virtual void selected_entity_changed(std::optional<scene::reflected_entity> entity) = 0;

        // At 2 Hz (08 §8.5), with the representation's reduction level (12 §9.1)
        virtual void statistics_changed(
            const scene::scene_statistics& statistics,
            const representation::representation_statistics& representation) = 0;

        // When the target changes, and when its extent changes
        virtual void follow_target_changed(const follow_target& target) = 0;

        // The entities that became stale or fresh (08 §8.4), after the publish that changed them. Never empty. The
        // scene tree's marker and the inspector's flag both come from the set these changes keep.
        virtual void stale_changed(std::vector<representation::stale_change> changes) = 0;

    protected:
        gui_sink() = default;
        gui_sink(const gui_sink&) = default;
        gui_sink& operator=(const gui_sink&) = default;
    };
} // namespace avis::visualizer::simulation

#endif
