#include "driver_host/record_hashes.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/simulation/run_file_hash.h"

#include <utility>

namespace avis::driver_host
{
    namespace wh = network::protocol::world_host;

    namespace
    {
        template<typename Reply>
        std::uint64_t hash_without_timings(Reply reply)
        {
            reply.timings.clear();
            const auto frame = network::encode_message(reply.step_index, reply);
            return frame ? simulation::content_hash(frame->span()) : 0;
        }
    } // namespace

    std::uint64_t reply_hash(wh::advance_reply reply)
    {
        return hash_without_timings(std::move(reply));
    }

    std::uint64_t reply_hash(wh::observe_reply reply)
    {
        return hash_without_timings(std::move(reply));
    }

    result<std::unique_ptr<record_hashes>> record_hashes::create(const std::filesystem::path& path)
    {
        auto file = application::hash_file::create(path);
        if (!file)
        {
            return std::unexpected{ std::move(file).error() };
        }
        return std::make_unique<record_hashes>(std::move(*file));
    }

    record_hashes::record_hashes(std::unique_ptr<std::ostream> output) :
        file_{ std::move(output), "driver host", "driver_host" }
    {}

    void record_hashes::samples(
        const std::uint64_t step,
        const std::span<const received_sample> received,
        const std::span<const wh::subscribed_sensor> sensors)
    {
        for (const received_sample& sample : received)
        {
            file_.write(
                step,
                "sample",
                sensors[sample.sensor].name,
                sample.sequence,
                application::sample_hash(sample.frame.span()));
        }
    }

    void record_hashes::stream(const std::uint64_t step, const std::span<const stream_frame> frames)
    {
        for (const stream_frame& message : frames)
        {
            file_.write(
                step,
                "stream",
                network::keys::to_string(message.channel),
                application::sequence_of(message.frame.span()),
                simulation::content_hash(message.frame.span()));
        }
    }

    void record_hashes::reply(const wh::advance_reply& reply)
    {
        file_.write(reply.step_index, "reply", "advance", reply.step_index, reply_hash(reply));
        file_.flush(reply.step_index);
    }

    void record_hashes::reply(const wh::observe_reply& reply)
    {
        file_.write(reply.step_index, "reply", "observe", reply.step_index, reply_hash(reply));
        file_.flush(reply.step_index);
    }
} // namespace avis::driver_host
