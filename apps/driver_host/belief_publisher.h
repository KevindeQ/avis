#ifndef AVIS_DRIVER_HOST_BELIEF_PUBLISHER_H
#define AVIS_DRIVER_HOST_BELIEF_PUBLISHER_H

// What a model believes and draws, as its host's scene stream (docs/design/05a-driver-host.md §6, 02 §6): the host's
// implementation of belief_writer, debug_draw, signal_sink and event_sink. It keeps the model's entities as they should
// be, and finish_step gives the messages that bring the Workbench's from the last step's there.
//
// Layers. An entity is published while its layer and its ancestors' layers are enabled. Enabling a layer creates its
// entities as they are by then; disabling one removes them. The ids a model gets therefore aren't the ones published:
// an entity gets its published id when it's created on the wire, and a new one after it was removed, so ids are never
// reused (02 §6.1), a parent's is below its children's, and the model's don't depend on the layers. Debug primitives
// are one geometry entity per layer, a root, cleared each step.
//
// The first mistake of a step is what finish_step fails with. Mistakes in belief are found whatever the layers;
// drawing into a disabled layer isn't looked at.
//
// Threads: the step executor's, except known_layers.

#include "driver_host/layer_drawing.h"
#include "driver_host/model/belief_writer.h"
#include "driver_host/model/debug_draw.h"
#include "driver_host/model/event_sink.h"
#include "driver_host/model/signal_sink.h"
#include "driver_host/step_output.h"

#include "avis/network/protocol/scene_stream.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host
{
    // A geometry_update's chunks stay within this (a larger chunk of a model's goes alone), well under the stream
    // class's limit (02 §4)
    inline constexpr std::size_t default_geometry_bytes = std::size_t{ 8 } << 20;

    class belief_publisher final :
        public model::belief_writer,
        public model::debug_draw,
        public model::signal_sink,
        public model::event_sink,
        public step_output
    {
    public:
        explicit belief_publisher(std::size_t geometry_bytes = default_geometry_bytes);

        // ---- step_output
        void
            start_run(std::string_view host_id, std::uint8_t host_index, network::protocol::entity_id vehicle) override;
        void enable_layers(std::span<const std::string> layers) override;
        result<std::vector<stream_frame>> finish_step(std::uint64_t step, std::uint64_t first_sequence) override;
        std::vector<std::string> known_layers() const override; // by name

        // ---- model::belief_writer
        model::entity_id vehicle() const override;
        model::entity_id create(model::entity_description description) override;
        void remove(model::entity_id entity) override;
        void set_pose(model::entity_id entity, const model::pose& local_pose, bool discontinuity) override;
        void set_extent(model::entity_id entity, const Eigen::Vector3f& extent) override;
        // Numeric properties are signals, published in every step that sets them; others when they change
        void set_property(
            model::entity_id entity, std::string_view key, model::property_value value, std::string_view unit) override;
        void remove_property(model::entity_id entity, std::string_view key) override;
        void set_geometry(model::entity_id entity, std::uint32_t chunk, model::geometry_chunk geometry) override;
        void remove_geometry(model::entity_id entity, std::uint32_t chunk) override;
        void clear_geometry(model::entity_id entity) override;

        // ---- model::debug_draw
        bool enabled(std::string_view layer) override;
        void line(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const model::draw_style& style) override;
        void polyline(
            std::string_view layer, std::span<const Eigen::Vector3d> points, const model::draw_style& style) override;
        void points(
            std::string_view layer, std::span<const Eigen::Vector3d> points, const model::draw_style& style) override;
        void
            box(std::string_view layer,
                const model::pose& pose,
                const Eigen::Vector3d& extent,
                const model::draw_style& style) override;
        void arrow(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const model::draw_style& style) override;
        void text(
            std::string_view layer,
            const Eigen::Vector3d& position,
            std::string_view text,
            const model::draw_style& style) override;

        // ---- model::signal_sink, model::event_sink
        void signal(std::string_view name, double value, std::string_view unit) override;
        void event(std::string_view name, std::string_view message) override;

    private:
        using wire_id = network::protocol::entity_id;

        // An entity's properties, and which of them the Workbench doesn't have yet
        class property_store
        {
        public:
            void set(std::string_view key, model::property_value value, std::string_view unit);
            void remove(std::string_view key);
            // The entity isn't on the wire any more
            void forget_published();
            // What changed, and it's published now
            std::optional<network::protocol::property_update> take_update(wire_id entity);

        private:
            struct record
            {
                network::protocol::property_value value;
                std::string unit;
                bool changed = true;
                bool published = false;
            };

            std::map<std::string, record, std::less<>> records_;
            std::set<std::string, std::less<>> removed_; // the Workbench has them
        };

        // An entity's chunks, likewise
        class chunk_store
        {
        public:
            void set(network::protocol::geometry_chunk chunk);
            void remove(std::uint32_t chunk);
            void clear();
            void forget_published();
            // The changed chunks in id order, and whether the Workbench drops the others first. Without `keep` the
            // published chunks' contents aren't kept.
            struct changes
            {
                std::vector<network::protocol::geometry_chunk> chunks;
                bool clear = false;
            };
            changes take_changes(bool keep);

        private:
            struct record
            {
                network::protocol::geometry_chunk chunk;
                bool changed = true;
                bool published = false;
            };

            std::map<std::uint32_t, record> records_;
            std::set<std::uint32_t> removed_; // the Workbench has them
            bool clear_ = false;
        };

        struct entity_record
        {
            // Current, pose and extent included; the ids are filled in when it's published
            network::protocol::entity_operation description;
            model::entity_id parent = model::no_entity;
            std::set<model::entity_id> children;
            bool layered = false; // it or an ancestor has a layer, so it may have to be published again
            wire_id wire = network::protocol::no_entity; // no_entity: not published
            wire_id wire_parent = network::protocol::no_entity;
            bool pose_changed = false;
            bool extent_changed = false;
            bool discontinuous = false;
            property_store properties;
            chunk_store chunks;
        };

        // What's drawn into a layer
        struct drawing_record
        {
            layer_drawing drawing;
            wire_id wire = network::protocol::no_entity;
            bool published = false; // the Workbench has primitives of the last step
        };

        void mistake(std::string what);
        std::string name_of(model::entity_id entity) const;
        // nullptr, and a mistake, when there's no such entity
        entity_record* find(model::entity_id entity, std::string_view call);
        property_store* properties_of(model::entity_id entity, std::string_view call);
        entity_record* geometry_of(model::entity_id entity, std::string_view call);
        void erase(model::entity_id entity);
        void unpublish(entity_record& record);
        void use_layer(std::string_view layer);
        bool is_enabled(std::string_view layer) const;
        // nullptr when the layer is disabled
        layer_drawing* drawing_of(std::string_view layer);
        // Whether a drawing's numbers are finite; otherwise a mistake
        bool check_drawn(bool finite, std::string_view layer);
        wire_id next_wire_id() noexcept;

        // finish_step's parts
        network::protocol::entity_update take_operations(std::uint64_t step);
        network::protocol::transform_update take_transforms(std::uint64_t step);
        network::protocol::entity_properties take_properties(std::uint64_t step);
        std::vector<network::protocol::geometry_update> take_geometry(std::uint64_t step);

        std::size_t geometry_bytes_;

        // The run
        std::string host_id_;
        std::uint8_t host_index_ = 0;
        wire_id vehicle_ = network::protocol::no_entity;
        std::uint64_t last_model_id_ = 0;
        std::uint64_t last_wire_id_ = 0;
        std::optional<std::string> mistake_;

        std::map<model::entity_id, entity_record> entities_; // a parent before its children
        property_store vehicle_properties_;
        std::map<std::string, drawing_record, std::less<>> drawings_;
        std::vector<network::protocol::timeline_event_entry> events_;

        // Since the last step: what left the wire, with its parent there; and what was created there
        std::map<wire_id, wire_id> removed_;
        std::map<wire_id, entity_record*> published_; // by finish_step, for its parts

        std::set<std::string, std::less<>> enabled_;
        std::set<std::string, std::less<>> used_layers_; // the step executor's copy of known_layers_
        mutable std::mutex mutex_;
        std::set<std::string, std::less<>> known_layers_;
    };
} // namespace avis::driver_host

#endif
