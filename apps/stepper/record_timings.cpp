#include "stepper/record_timings.h"

#include "application/executable.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <utility>

namespace avis::stepper
{
    namespace
    {
        // A CSV field: quoted when it holds a comma, a quote or a line break
        std::string csv_field(const std::string_view text)
        {
            if (text.find_first_of(",\"\r\n") == std::string_view::npos)
            {
                return std::string{ text };
            }
            std::string quoted{ "\"" };
            for (const char c : text)
            {
                quoted += c;
                if (c == '"')
                {
                    quoted += '"';
                }
            }
            quoted += '"';
            return quoted;
        }
    } // namespace

    result<std::unique_ptr<record_timings>> record_timings::create(const std::filesystem::path& path)
    {
        auto file = std::make_unique<std::ofstream>(path, std::ios::binary | std::ios::trunc);
        if (!*file)
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("--record-timings: couldn't create {}", application::utf8(path))) };
        }
        return std::make_unique<record_timings>(std::move(file));
    }

    record_timings::record_timings(std::unique_ptr<std::ostream> output) : output_{ std::move(output) }
    {
        *output_ << "run,step,process,item,value\n";
        output_->flush();
    }

    void record_timings::stream(const std::string_view source, const std::size_t frame_size)
    {
        auto found = streams_.find(source);
        if (found == streams_.end())
        {
            found = streams_.emplace(std::string{ source }, std::pair<std::uint64_t, std::uint64_t>{}).first;
        }
        found->second.first += frame_size;
        ++found->second.second;
    }

    void record_timings::sample(const std::string_view name, const std::size_t frame_size)
    {
        auto found = samples_.find(name);
        if (found == samples_.end())
        {
            found = samples_.emplace(std::string{ name }, 0).first;
        }
        found->second += frame_size;
    }

    void record_timings::committed(
        const network::protocol::world::step_result& result, const std::chrono::microseconds step_time)
    {
        const std::uint64_t step = result.step_index;
        write(step, "stepper", "step_us", static_cast<std::uint64_t>(std::max<std::int64_t>(0, step_time.count())));
        for (const auto& [source, totals] : streams_)
        {
            write(step, "stepper", std::format("stream_bytes.{}", source), totals.first);
            write(step, "stepper", std::format("stream_messages.{}", source), totals.second);
        }
        for (const auto& [name, bytes] : samples_)
        {
            write(step, "stepper", std::format("sample_bytes.{}", name), bytes);
        }
        streams_.clear();
        samples_.clear();
        for (const network::protocol::world::process_timings& process : result.timings)
        {
            const std::string_view name = process.process.empty() ? std::string_view{ "world" } : process.process;
            for (const network::protocol::phase_timing& phase : process.phases)
            {
                write(step, name, std::format("{}_us", phase.name), phase.microseconds);
            }
        }
        output_->flush();
    }

    void record_timings::write(
        const std::uint64_t step,
        const std::string_view process,
        const std::string_view item,
        const std::uint64_t value)
    {
        *output_ << std::format("{},{},{},{},{}\n", run_, step, csv_field(process), csv_field(item), value);
    }
} // namespace avis::stepper
