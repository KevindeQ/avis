#ifndef AVIS_TESTS_WORLD_RECORDING_SCENE_SINK_H
#define AVIS_TESTS_WORLD_RECORDING_SCENE_SINK_H

// The World's outputs without a network (docs/tasks/19-world.md §19.9, §19.15): recording_scene_sink keeps every
// scene stream message and sample it's given, in order, with its destination and bytes; fake_step_wiring wires a
// run to fake_host_channels and to the recording sink, with optional contact and sensor stages.

#include "world/fake_host_channel.h"
#include "world/scene_sink.h"
#include "world/step_wiring.h"

#include "avis/network/protocol/message_type.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace avis::tests
{
    struct recorded_message
    {
        std::string destination; // "scene/{channel}", "objects/{host_id}", or the sensor key
        std::vector<std::byte> bytes; // the frame
        network::protocol::message_type type{}; // from its header
        std::uint64_t sequence = 0;

        bool operator==(const recorded_message&) const = default;
    };

    class recording_scene_sink final : public world::scene_sink, public world::sample_sink
    {
    public:
        void publish(network::keys::world_scene_channel channel, std::span<const std::byte> frame) override;
        void publish(std::string_view key, std::span<const std::byte> frame) override;
        void publish_objects(std::string_view host_id, std::span<const std::byte> frame) override;

        std::vector<recorded_message> messages() const;
        std::size_t size() const;
        void clear();

    private:
        void record(std::string destination, std::span<const std::byte> frame);

        mutable std::mutex mutex_;
        std::vector<recorded_message> messages_;
    };

    class fake_step_wiring final : public world::step_wiring
    {
    public:
        explicit fake_step_wiring(recording_scene_sink& sink) noexcept : sink_{ sink } {}

        // Set before step 0: how each new channel is set up (its scripts, its drive), and the stages to wire
        std::function<void(std::size_t host_index, fake_host_channel& channel)> on_channel;
        std::function<std::unique_ptr<world::contact_stage>(const world::wired_run& run)> contacts;
        std::function<std::unique_ptr<world::sensor_stage>(const world::wired_run& run)> sensors;
        std::function<std::unique_ptr<world::capture_stage>(const world::wired_run& run)> captures;
        // The samples' sink instead of the recording one
        std::function<std::unique_ptr<world::sample_sink>(const world::wired_run& run)> samples;

        // The last wired run's channel of a host; owned by the executor's run
        fake_host_channel& channel(std::size_t host_index) const;
        std::size_t wirings() const noexcept
        {
            return wirings_;
        }

        result<std::unique_ptr<world::host_channel>> host_channel_for(
            const world::wired_run& run, std::size_t host_index, application::work_queue& timers) override;
        result<std::unique_ptr<world::scene_sink>> scene_sink_for(const world::wired_run& run) override;
        result<std::unique_ptr<world::sample_sink>> sample_sink_for(const world::wired_run& run) override;
        result<std::unique_ptr<world::contact_stage>> contact_stage_for(const world::wired_run& run) override;
        result<std::unique_ptr<world::sensor_stage>> sensor_stage_for(const world::wired_run& run) override;
        result<std::unique_ptr<world::capture_stage>> capture_stage_for(const world::wired_run& run) override;

    private:
        recording_scene_sink& sink_;
        std::vector<fake_host_channel*> channels_;
        std::size_t wirings_ = 0;
    };
} // namespace avis::tests

#endif
