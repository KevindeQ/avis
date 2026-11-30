#include "world/record_hashes.h"

#include "avis/network/framing.h"
#include "avis/simulation/run_file_hash.h"

#include <format>
#include <utility>

namespace avis::world
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;

    std::uint64_t result_hash(protocol::world::step_result result)
    {
        result.timings.clear();
        const auto frame = network::encode_message(result.step_index, result);
        return frame ? simulation::content_hash(frame->span()) : 0;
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

    record_hashes::record_hashes(std::unique_ptr<std::ostream> output) : file_{ std::move(output), "world", "world" } {}

    void record_hashes::begin_run()
    {
        const std::scoped_lock lock{ mutex_ };
        file_.begin_run();
        requests_.clear();
    }

    void record_hashes::request_answered(
        const wh::request_prefix& prefix, const std::string_view request, const std::span<const std::byte> reply)
    {
        const std::uint64_t hash = simulation::content_hash(reply);
        const std::scoped_lock lock{ mutex_ };
        requests_.emplace(prefix.step_index, prefix.host_id, prefix.request_index, std::string{ request }, hash);
    }

    void record_hashes::step(
        const std::span<const item> samples,
        const std::span<const item> stream,
        const protocol::world::step_result& result)
    {
        const std::uint64_t step = result.step_index;
        const std::scoped_lock lock{ mutex_ };
        for (const item& sample : samples)
        {
            file_.write(
                step,
                "sample",
                sample.name,
                application::sequence_of(sample.frame),
                application::sample_hash(sample.frame));
        }
        for (const item& message : stream)
        {
            file_.write(
                step,
                "stream",
                message.name,
                application::sequence_of(message.frame),
                simulation::content_hash(message.frame));
        }
        // A request of a later step is written with it
        while (!requests_.empty() && std::get<0>(*requests_.begin()) <= step)
        {
            const auto entry = requests_.extract(requests_.begin());
            const auto& [of_step, host, index, request, hash] = entry.value();
            file_.write(of_step, "request", std::format("{}/{}", host, request), index, hash);
        }
        file_.write(step, "reply", "step_result", step, result_hash(result));
        file_.flush(step);
    }
} // namespace avis::world
