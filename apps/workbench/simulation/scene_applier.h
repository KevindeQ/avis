#ifndef AVIS_WORKBENCH_SIMULATION_SCENE_APPLIER_H
#define AVIS_WORKBENCH_SIMULATION_SCENE_APPLIER_H

// Writes a committed step's messages to the scene (docs/design/08-scene-management.md §3.1; 03 §4.3 step 1; docs/tasks/
// 12-workbench.md §12.17), with the update stamps of 08 §8.4, and gives back what isn't scene: the events, the signals,
// the ideal_objects records and the sun.
//
// The messages were checked one by one when they were decoded. What only shows against the scene (an entity that isn't
// there, an id taken or of another source, a parent that can't be) is a problem: that part of the message is skipped,
// the rest is applied, and the step counts as committed. The caller treats a problem as a protocol_error (02 §8). A
// reference to an entity that was there and went with its parent isn't one: another source's delete can be ahead of
// what a host sends in the same step.
//
// World tiles get their entities under a `world` group, with ids in the helper range since the stream gives them none,
// and without streamed_entity: *Reset* keeps them (12 §12), a new run replaces them.
//
// Owned and used by the simulation thread, like the scene it writes.

#include "simulation/scene_stream.h"
#include "simulation/streamed_entity_index.h"

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"
#include "avis/scene/types.h"
#include "avis/simulation/time.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace avis::workbench::simulation
{
    // A run's hosts, in the stream's order, with what the World's load reply gave them (02 §5.5)
    struct run_host
    {
        std::string id;
        std::uint8_t index = 0;
        network::protocol::entity_id vehicle = network::protocol::no_entity;
    };

    struct run_description
    {
        std::vector<run_host> hosts;

        // The host setups' contact meshes and display models, by XXH3-64: what a mesh_asset's hash names (02 §6.2)
        std::unordered_map<std::uint64_t, std::filesystem::path> mesh_files;
    };

    struct committed_event
    {
        std::size_t source = 0; // like stream_message's
        network::protocol::timeline_event_entry event;
    };

    // A numeric property as the step set it (02 §6.5)
    struct committed_signal
    {
        std::size_t source = 0;
        network::protocol::entity_id entity = network::protocol::no_entity;
        std::string key;
        double value = 0.0;
        std::string unit;
    };

    struct committed_objects
    {
        std::size_t host = 0;
        network::protocol::world_host::ideal_objects_record record;
    };

    // A debug layer an entity_update named (12 §11.2)
    struct committed_layer
    {
        std::size_t source = 0;
        std::string layer;

        friend bool operator==(const committed_layer&, const committed_layer&) = default;
    };

    struct applied_step
    {
        std::vector<committed_event> events; // in the messages' order
        std::vector<committed_layer> layers; // the layers of the entities created, once each, in the messages' order
        std::vector<committed_signal> signals;
        std::vector<committed_objects> objects;
        std::optional<network::protocol::sun> sun; // with world_tiles
        std::vector<error> problems; // protocol_error_kind::invalid_value
    };

    class scene_applier
    {
    public:
        // The name of the group the world's tiles are under (08 §4.2)
        static constexpr const char* world_group_name = "world";

        // Destroys every streamed entity and the last run's tiles (08 §3.1)
        void begin_run(scene::scene& scene, run_description run);

        // A host's load succeeded: its entities go (02 §5.8). The World's, its vehicle among them, stay.
        void clear_host(scene::scene& scene, std::size_t host);

        // Step 1 of the tick sequence (08 §9.6), in the messages' order
        applied_step apply(
            scene::scene& scene,
            std::vector<stream_message> messages,
            avis::simulation::step_index step,
            avis::simulation::simulation_duration time);

        const streamed_entity_index& index() const noexcept
        {
            return index_;
        }

    private:
        // The message being applied
        struct context
        {
            scene::scene& scene;
            applied_step& applied;
            scene::components::update_time now;
            std::size_t source = 0;
            std::uint64_t sequence = 0;
        };

        void apply_message(context& step, network::protocol::entity_update& message);
        void apply_message(context& step, network::protocol::world_tiles& message);
        void apply_message(context& step, network::protocol::transform_update& message);
        void apply_message(context& step, network::protocol::vehicle_state_update& message);
        void apply_message(context& step, network::protocol::entity_properties& message);
        void apply_message(context& step, network::protocol::geometry_update& message);
        void apply_message(context& step, network::protocol::timeline_event& message);

        void create(context& step, network::protocol::entity_operation& operation);
        void remove(context& step, network::protocol::entity_id id);

        // The entity to change; none, with a problem unless it went earlier in the run, when it isn't there
        std::optional<scene::entity> target(context& step, network::protocol::entity_id id, const char* what);

        // Whether the source may create, move and draw the entity: it's one of its own
        bool owns(std::size_t source, network::protocol::entity_id id) const noexcept;
        bool is_vehicle_of(std::size_t source, network::protocol::entity_id id) const noexcept; // the host's own

        void destroy(scene::scene& scene, scene::entity entity);
        void destroy_tiles(scene::scene& scene);
        void problem(context& step, std::string message);

        run_description run_;
        streamed_entity_index index_;
        std::unordered_set<network::protocol::entity_id> gone_; // destroyed in this run
        std::optional<scene::entity> tiles_; // the world group
    };

    // Destroys every streamed entity and the helpers that represented one outside its subtree (trails live under
    // `helpers`, 08 §8.2)
    void destroy_streamed_entities(scene::scene& scene);
} // namespace avis::workbench::simulation

#endif
