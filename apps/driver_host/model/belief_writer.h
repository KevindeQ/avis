#ifndef AVIS_DRIVER_HOST_MODEL_BELIEF_WRITER_H
#define AVIS_DRIVER_HOST_MODEL_BELIEF_WRITER_H

// What a model believes, as entities of the scene (docs/design/05a-driver-host.md §6.1, 02 §6): perceived objects,
// belief geometry, planned trajectories. Everything written during a step belongs to it and is published with it. The
// host's implementation is belief_publisher (task 20.7), a test's recording_belief_writer (20.10).
//
// Writing never fails at the call. Using an entity that doesn't exist, moving the vehicle entity, non-finite numbers or
// indices out of range make the step a host_fault that says so.

#include "driver_host/model/types.h"

#include <Eigen/Core>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace avis::driver_host::model
{
    // For the scene tree's icons and filters, never for logic
    enum class entity_category : std::uint8_t
    {
        group,
        object,
        geometry, // what set_geometry writes to
        route // likewise
    };

    enum class display_shape : std::uint8_t
    {
        none,
        box,
        vehicle,
        axes
    };

    struct entity_display
    {
        display_shape shape = display_shape::none;
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // full size, m
        model::color color;
        float opacity = 1.0f;
    };

    struct entity_description
    {
        std::string name; // in the scene tree
        entity_category category = entity_category::object;
        entity_id parent = no_entity; // no_entity: the world's root; belief_writer::vehicle(); or one created before
        std::string layer; // the debug layer it belongs to ("perception/clusters"); empty: none
        entity_display display;
        pose local_pose; // relative to the parent
        bool pickable = true;
        bool hidden_by_default = false;
    };

    using property_value = std::variant<bool, std::int64_t, double, std::string, Eigen::Vector3d>;

    enum class geometry_topology : std::uint8_t
    {
        triangles,
        lines,
        line_strip,
        points
    };

    enum class draw_layer : std::uint8_t
    {
        world,
        overlay // in front of everything
    };

    struct geometry_style
    {
        model::color color;
        float opacity = 1.0f;
        bool lit = false;
        float line_width = 1.0f; // px
        float point_size = 0.1f; // m
        model::draw_layer draw_layer = draw_layer::world;
    };

    struct geometry_label
    {
        Eigen::Vector3f position = Eigen::Vector3f::Zero(); // relative to the chunk's origin
        std::string text;
    };

    // A part of an entity's geometry, replaced as a whole. Optional arrays are empty when absent.
    struct geometry_chunk
    {
        geometry_topology topology = geometry_topology::triangles;
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // relative to the entity
        std::vector<Eigen::Vector3f> positions; // relative to origin
        std::vector<std::uint32_t> indices; // triangles and lines
        std::vector<Eigen::Vector3f> normals; // per vertex
        std::vector<color> colors; // per vertex
        geometry_style style;
        std::vector<geometry_label> labels;
    };

    class belief_writer
    {
    public:
        virtual ~belief_writer() = default;

        // The model's vehicle, the World's entity: a parent for belief entities, and a target for properties. Its pose
        // is what advance reports.
        virtual entity_id vehicle() const = 0;

        // Ids are never reused within a run
        virtual entity_id create(entity_description description) = 0;
        // The entity and its subtree
        virtual void remove(entity_id entity) = 0;

        // `discontinuity` is a jump: the Workbench shows the new pose without interpolating
        virtual void set_pose(entity_id entity, const pose& local_pose, bool discontinuity = false) = 0;
        virtual void set_extent(entity_id entity, const Eigen::Vector3f& extent) = 0;

        // Dotted keys group the inspector's rows ("perception.classification"). Numeric properties are signals.
        virtual void
            set_property(entity_id entity, std::string_view key, property_value value, std::string_view unit = {}) = 0;
        virtual void remove_property(entity_id entity, std::string_view key) = 0;

        // Of a geometry or route entity: replaces, removes and drops chunks by the caller's ids
        virtual void set_geometry(entity_id entity, std::uint32_t chunk, geometry_chunk geometry) = 0;
        virtual void remove_geometry(entity_id entity, std::uint32_t chunk) = 0;
        virtual void clear_geometry(entity_id entity) = 0;
    };
} // namespace avis::driver_host::model

#endif
