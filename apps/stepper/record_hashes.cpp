#include "stepper/record_hashes.h"

#include "avis/network/framing.h"
#include "avis/simulation/run_file_hash.h"

#include <utility>

namespace avis::stepper
{
    std::uint64_t result_hash(network::protocol::world::step_result result)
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

    record_hashes::record_hashes(std::unique_ptr<std::ostream> output) :
        file_{ std::move(output), "stepper", "stepper" }
    {}

    void record_hashes::stream(
        const std::uint64_t step, const std::string_view name, const std::uint64_t sequence, const std::uint64_t hash)
    {
        file_.write(step, "stream", name, sequence, hash);
    }

    void record_hashes::sample(
        const std::uint64_t step, const std::string_view name, const std::uint64_t sequence, const std::uint64_t hash)
    {
        file_.write(step, "sample", name, sequence, hash);
    }

    void record_hashes::committed(const network::protocol::world::step_result& result)
    {
        file_.write(result.step_index, "reply", "step_result", result.step_index, result_hash(result));
        file_.flush(result.step_index);
    }
} // namespace avis::stepper
