#include "world/recording_scene_sink.h"

#include "avis/network/framing.h"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <utility>

namespace avis::tests
{
    namespace
    {
        // Forwards to the test's sink, which outlives every run
        class forwarding_sink final : public world::scene_sink, public world::sample_sink
        {
        public:
            explicit forwarding_sink(recording_scene_sink& sink) noexcept : sink_{ sink } {}

            void publish(
                const network::keys::world_scene_channel channel, const std::span<const std::byte> frame) override
            {
                sink_.publish(channel, frame);
            }

            void publish(const std::string_view key, const std::span<const std::byte> frame) override
            {
                static_cast<world::sample_sink&>(sink_).publish(key, frame);
            }

            void publish_objects(const std::string_view host_id, const std::span<const std::byte> frame) override
            {
                sink_.publish_objects(host_id, frame);
            }

        private:
            recording_scene_sink& sink_;
        };
    } // namespace

    void recording_scene_sink::publish(
        const network::keys::world_scene_channel channel, const std::span<const std::byte> frame)
    {
        record(std::format("scene/{}", network::keys::to_string(channel)), frame);
    }

    void recording_scene_sink::publish(const std::string_view key, const std::span<const std::byte> frame)
    {
        record(std::string{ key }, frame);
    }

    void recording_scene_sink::publish_objects(const std::string_view host_id, const std::span<const std::byte> frame)
    {
        record(std::format("objects/{}", host_id), frame);
    }

    void recording_scene_sink::record(std::string destination, const std::span<const std::byte> frame)
    {
        recorded_message message{ .destination = std::move(destination), .bytes = { frame.begin(), frame.end() } };
        if (auto header = network::decode_header(frame))
        {
            message.type = header->message_type;
            message.sequence = header->sequence;
        }
        const std::scoped_lock lock{ mutex_ };
        messages_.push_back(std::move(message));
    }

    std::vector<recorded_message> recording_scene_sink::messages() const
    {
        const std::scoped_lock lock{ mutex_ };
        return messages_;
    }

    std::size_t recording_scene_sink::size() const
    {
        const std::scoped_lock lock{ mutex_ };
        return messages_.size();
    }

    void recording_scene_sink::clear()
    {
        const std::scoped_lock lock{ mutex_ };
        messages_.clear();
    }

    fake_host_channel& fake_step_wiring::channel(const std::size_t host_index) const
    {
        REQUIRE(host_index < channels_.size());
        return *channels_[host_index];
    }

    result<std::unique_ptr<world::host_channel>> fake_step_wiring::host_channel_for(
        const world::wired_run& run, const std::size_t host_index, application::work_queue& /*timers*/)
    {
        if (host_index == 0)
        {
            channels_.clear();
            ++wirings_;
        }
        auto channel = std::make_unique<fake_host_channel>(
            static_cast<std::uint8_t>(host_index), run.hosts[host_index].host->request.debug_mode != 0);
        if (on_channel)
        {
            on_channel(host_index, *channel);
        }
        channels_.push_back(channel.get());
        return std::unique_ptr<world::host_channel>{ std::move(channel) };
    }

    result<std::unique_ptr<world::scene_sink>> fake_step_wiring::scene_sink_for(const world::wired_run& /*run*/)
    {
        return std::make_unique<forwarding_sink>(sink_);
    }

    result<std::unique_ptr<world::sample_sink>> fake_step_wiring::sample_sink_for(const world::wired_run& run)
    {
        if (samples)
        {
            return samples(run);
        }
        return std::make_unique<forwarding_sink>(sink_);
    }

    result<std::unique_ptr<world::contact_stage>> fake_step_wiring::contact_stage_for(const world::wired_run& run)
    {
        return contacts ? contacts(run) : nullptr;
    }

    result<std::unique_ptr<world::capture_stage>> fake_step_wiring::capture_stage_for(const world::wired_run& run)
    {
        return captures ? captures(run) : nullptr;
    }

    result<std::unique_ptr<world::sensor_stage>> fake_step_wiring::sensor_stage_for(const world::wired_run& run)
    {
        return sensors ? sensors(run) : nullptr;
    }
} // namespace avis::tests
