#ifndef AVIS_STEPPER_RECORD_TIMINGS_H
#define AVIS_STEPPER_RECORD_TIMINGS_H

// The stepper's --record-timings (docs/tasks/21-stepper-and-milestone-1.md §21.5): what each committed step cost, for
// the performance baseline. Unlike --record-hashes, these vary from run to run and are never compared.
//
// A CSV file, one value per line, after the header "run,step,process,item,value":
// - process "stepper": step_us, from the step request's send to its commit; stream_bytes.{source} and
//   stream_messages.{source} (the source "world" or the host's scenario id), the scene stream frames the step holds,
//   headers included; sample_bytes.{host}/{sensor}, the observed lidar samples' frames;
// - process "world" and each host's scenario id: {phase}_us for each phase timing of the step result (02 §5.7), in
//   their order.
// A step's lines are flushed with its last one. Only committed steps are in the file.
//
// Not thread-safe.

#include "avis/error.h"
#include "avis/network/protocol/world/control.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>

namespace avis::stepper
{
    class record_timings
    {
    public:
        // Creates the file, replacing one that's there; invalid_configuration when it can't
        static result<std::unique_ptr<record_timings>> create(const std::filesystem::path& path);

        explicit record_timings(std::unique_ptr<std::ostream> output);

        // A load starts: the next lines' run
        void begin_run() noexcept
        {
            ++run_;
        }

        // A stream message or an observed sample of the step being committed
        void stream(std::string_view source, std::size_t frame_size);
        void sample(std::string_view name, std::size_t frame_size);

        // The step's lines: what stream() and sample() gathered, then the result's phase timings
        void committed(const network::protocol::world::step_result& result, std::chrono::microseconds step_time);

    private:
        void write(std::uint64_t step, std::string_view process, std::string_view item, std::uint64_t value);

        std::unique_ptr<std::ostream> output_;
        std::uint64_t run_ = 0;
        std::map<std::string, std::pair<std::uint64_t, std::uint64_t>, std::less<>> streams_; // bytes, messages
        std::map<std::string, std::uint64_t, std::less<>> samples_; // bytes
    };
} // namespace avis::stepper

#endif
