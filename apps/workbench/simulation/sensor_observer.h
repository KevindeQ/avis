#ifndef AVIS_WORKBENCH_SIMULATION_SENSOR_OBSERVER_H
#define AVIS_WORKBENCH_SIMULATION_SENSOR_OBSERVER_H

// What the Workbench observes besides the scene streams (docs/design/12-workbench.md §11.1, 02 §7.3, 02a §5, §6.3;
// docs/tasks/12-workbench.md §12.20): the lidars it shows in 3D and the ideal_objects answers.
//
// - Lidars: each host's load reply lists the World's lidar keys (02 §5.8). Showing one is opt-in, per host and the
//   sensor's name, and the choice stays across loads. A shown lidar has a subscriber on its key; its samples are staged
//   by sample sequence and **hold the commit** (D-238): the observer is the scene stream's commit_condition, so step k
//   waits for the step result's range of every shown lidar. On commit, apply() pushes the samples into the sensor
//   entity's lidar_points (03 §4.3 step 2), keeping `retention` sweeps.
// - A lidar shown during a run holds from a step the caller names (the first one not sent yet): samples of a step
//   already sent may have gone before the subscriber was there. Hidden, its sweeps leave the scene at once.
// - Objects: the World's objects/{host_id} records are in its commit range, so scene_applier hands them over with the
//   step. A per-host toggle that sends nothing draws the last step's boxes, as line geometry on a helper that
//   represents the host's vehicle: under it for answers in the vehicle frame, at the root for the run frame.
//
// Threads: receive() is any thread's (Zenoh's: it reads the header, copies the frame and queues it). Everything else is
// the simulation thread's, which decodes.

#include "simulation/scene_applier.h"
#include "simulation/scene_stream.h"

#include "avis/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"
#include "avis/scene/scene.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    // A lidar of the run, for the host panel and the sensor's context menu
    // A host's sensor entity: named after the sensor under the host's vehicle, or `{host_id} {name}` at the root for a
    // world-bound one
    std::optional<scene::entity>
        find_sensor_entity(const scene::scene& scene, std::string_view host_id, std::string_view name);

    struct observed_lidar
    {
        std::size_t host = 0;
        std::uint32_t sensor_id = 0;
        std::string name; // the host setup's
        bool shown = false;
    };

    // A shown lidar's sample of a committed step, as apply() takes it
    struct committed_sample
    {
        std::size_t host = 0;
        std::string_view sensor; // the host setup's name
        std::uint64_t sequence = 0; // the sample sequence
        std::uint64_t frame_hash = 0; // the XXH3-64 of its frame
        std::size_t frame_size = 0; // its frame's bytes, header included
    };

    struct sensor_observer_options
    {
        std::function<void()> arrived; // after each sample, on the thread that received it: the coordinator's activity
        std::uint8_t retention = 1; // sweeps kept per lidar (lidar_points::retention)
        // In apply(), each readable sample of the step, by lidar and sequence: the stepper's hashes (13 §6)
        std::function<void(const committed_sample&)> committed;
    };

    class sensor_observer final : public commit_condition
    {
    public:
        using clock = std::chrono::steady_clock;

        // The helpers' names end with this, after the host's id
        static constexpr std::string_view objects_helper_suffix = " objects";

        // Without a session nothing is subscribed: whoever has the samples calls receive(). The session outlives it.
        sensor_observer(
            network::session* session, std::vector<std::string> host_ids, sensor_observer_options options = {});
        ~sensor_observer() override;

        sensor_observer(const sensor_observer&) = delete;
        sensor_observer& operator=(const sensor_observer&) = delete;

        // A World's load: every host's lidars and their subscriptions go, what was staged too, and the object boxes'
        // helpers. Which lidars are shown, and the objects toggles, stay.
        void begin_run(scene::scene& scene);

        // A host's load reply: its lidars replace the ones it had (the other kinds are for later milestones), and the
        // shown ones are subscribed. Fails with the session's declaration errors; the lidars are kept, unsubscribed.
        result<void> set_sensors(std::size_t host, std::span<const network::protocol::host::loaded_sensor> sensors);

        std::vector<observed_lidar> lidars() const;

        // Shows or hides a lidar of the host by name. Shown, it holds the commit from step `first_held` on. Hidden, its
        // sweeps leave the scene and it no longer holds anything. False for a lidar the host doesn't have (the choice
        // is kept for its next load), or when its subscription fails (logged).
        bool show(scene::scene& scene, std::size_t host, std::string_view name, bool shown, std::uint64_t first_held);

        bool shown(std::size_t host, std::string_view name) const;

        // Any thread: a sample of the host's sensor
        void receive(std::size_t host, std::uint32_t sensor_id, std::span<const std::byte> frame);

        // commit_condition: every shown lidar's range of the step is staged
        bool complete(const network::protocol::world::step_result& result) override;
        clock::time_point last_arrival() const noexcept override;
        std::string describe_missing(const network::protocol::world::step_result& result) override;

        // 03 §4.3 step 2, after the scene stream's messages: each shown lidar's samples of the step become sweeps of
        // its sensor entity. Problems don't stop the rest: a lidar without its sensor entity, a sample that can't be
        // read or isn't of the step (protocol_error_kind::invalid_value).
        std::vector<error> apply(scene::scene& scene, const network::protocol::world::step_result& result);

        // ---- objects

        // The step's records, as scene_applier took them: they replace the last step's, and the shown hosts' boxes
        // follow
        void apply_objects(scene::scene& scene, std::span<const committed_objects> records);

        // A presentation change: the host's boxes appear from the last step's records, or go
        void show_objects(scene::scene& scene, std::size_t host, bool shown);

        bool objects_shown(std::size_t host) const;

        std::size_t host_count() const noexcept
        {
            return hosts_.size();
        }

    private:
        struct staged_sample
        {
            std::optional<network::protocol::world_host::lidar_points> points; // none: it couldn't be read
            std::string problem;
            std::uint64_t frame_hash = 0;
            std::size_t frame_size = 0;
        };

        struct lidar_state
        {
            std::size_t host = 0;
            std::uint32_t sensor_id = 0;
            std::string name;
            std::string key;
            bool shown = false;
            std::uint64_t first_held = 0; // the first step it holds
            std::uint64_t token = 0; // its subscription's; 0: none, nothing arriving is kept
            std::uint64_t next = 0; // the first sample sequence not taken yet
            std::map<std::uint64_t, staged_sample> staged; // by sample sequence
            std::optional<network::subscriber> subscriber;
        };

        struct host_state
        {
            std::string id;
            bool objects_shown = false;
            std::vector<network::protocol::world_host::ideal_objects_record> records; // the last step's
            std::vector<scene::entity> helpers; // the boxes' helpers: vehicle frame, run frame
        };

        struct arrived_sample
        {
            std::uint64_t token = 0;
            std::uint64_t sequence = 0;
            bool header_ok = true;
            network::message_buffer frame;
        };

        // A sample for a subscription; dropped when it's gone
        void receive_token(std::uint64_t token, std::span<const std::byte> frame);

        // Decodes and stages what has arrived for the subscriptions that still are
        void drain();

        lidar_state* find(std::size_t host, std::string_view name);
        const lidar_state* find(std::size_t host, std::string_view name) const;

        // A new token, subscribing when there's a session; staged samples go
        result<void> subscribe(lidar_state& lidar);
        void unsubscribe(lidar_state& lidar);

        // The lidar's range in the step result; none when it isn't listed
        static const network::protocol::world::sensor_range* range_of(
            const network::protocol::world::step_result& result, const host_state& host, const lidar_state& lidar);

        // Whether the lidar holds the step and misses a sample of it; the first missing sequence
        std::optional<std::uint64_t> missing(const network::protocol::world::step_result& result, lidar_state& lidar);

        void draw_objects(scene::scene& scene, std::size_t host);
        void remove_objects(scene::scene& scene, host_state& host);

        network::session* session_;
        sensor_observer_options options_;
        std::vector<host_state> hosts_;
        std::vector<lidar_state> lidars_;
        std::map<std::pair<std::size_t, std::string>, bool, std::less<>> choices_; // shown, by host and name

        std::mutex mutex_;
        std::vector<arrived_sample> arrived_;
        std::map<std::pair<std::size_t, std::uint32_t>, std::uint64_t> tokens_; // the subscriptions, by host and id
        std::uint64_t next_token_ = 1; // simulation thread

        std::atomic<clock::duration::rep> last_arrival_{ 0 };
    };
} // namespace avis::workbench::simulation

#endif
