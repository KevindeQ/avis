#include "driver_host/model_testing/conformance.h"

#include "avis/simulation/parameter_schema.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <format>
#include <optional>
#include <thread>
#include <utility>

namespace avis::driver_host::model_testing
{
    namespace
    {
        struct step_transcript
        {
            model::vehicle_state state;
            std::vector<std::pair<network::keys::host_scene_channel, std::vector<std::byte>>> frames;
        };

        // All that came out of a run
        struct transcript
        {
            std::optional<error> failure;
            std::string failed_at; // "load" or "step 7"
            std::vector<step_transcript> steps;
            std::vector<request_record> requests;
            std::vector<recorded_signal> signals;
            std::vector<recorded_event> events;
            std::vector<std::string> layers; // the model's
        };

        std::vector<std::uint64_t> bits_of(const model::vehicle_state& state)
        {
            std::vector<std::uint64_t> bits{ static_cast<std::uint64_t>(state.time_ns),
                                             state.discontinuity ? std::uint64_t{ 1 } : std::uint64_t{ 0 },
                                             std::bit_cast<std::uint64_t>(state.speed),
                                             std::bit_cast<std::uint64_t>(state.steering_angle) };
            const auto add = [&](const auto& values)
            {
                for (const double value : values)
                {
                    bits.push_back(std::bit_cast<std::uint64_t>(value));
                }
            };
            add(state.pose.position);
            add(state.pose.orientation.coeffs());
            add(state.linear_velocity);
            add(state.angular_velocity);
            add(state.acceleration);
            return bits;
        }

        bool same_state(const step_transcript& a, const step_transcript& b)
        {
            return bits_of(a.state) == bits_of(b.state);
        }

        bool same_frames(const step_transcript& a, const step_transcript& b)
        {
            return a.frames == b.frames;
        }

        transcript run_of(const model::model_info& info, const conformance_case& run, const bench_options& options)
        {
            transcript recorded;
            fake_world world = *run.world;
            {
                model_bench bench{ info, world, options, run.samples };
                if (auto loaded = bench.load(); !loaded)
                {
                    recorded.failure = std::move(loaded).error();
                    recorded.failed_at = "load";
                }
                while (!recorded.failure && bench.next_step() < run.steps)
                {
                    auto stepped = bench.step();
                    if (!stepped)
                    {
                        recorded.failure = std::move(stepped).error();
                        recorded.failed_at = std::format("step {}", bench.next_step() - 1);
                        break;
                    }
                    step_transcript& step = recorded.steps.emplace_back();
                    step.state = stepped->state;
                    for (const stream_frame& frame : stepped->frames)
                    {
                        const std::span<const std::byte> bytes = std::as_const(frame.frame).span();
                        step.frames.emplace_back(frame.channel, std::vector(bytes.begin(), bytes.end()));
                    }
                }
                recorded.signals = bench.output().signals.signals();
                recorded.events = bench.output().events.events();
                recorded.layers = bench.output().publisher.known_layers();
            } // the model's destructor may ask too
            recorded.requests = world.requests();
            return recorded;
        }

        // The first difference, or nullopt
        std::optional<std::string> difference(const transcript& first, const transcript& other, const bool frames_too)
        {
            const std::size_t steps = std::min(first.steps.size(), other.steps.size());
            for (std::size_t k = 0; k < steps; ++k)
            {
                if (!same_state(first.steps[k], other.steps[k]))
                {
                    return std::format("advance {} reports another state", k);
                }
                if (frames_too && !same_frames(first.steps[k], other.steps[k]))
                {
                    return std::format("step {} publishes other frames", k);
                }
            }
            if (first.failed_at != other.failed_at ||
                (first.failure && first.failure->message != other.failure->message))
            {
                const auto end_of = [](const transcript& run)
                { return run.failure ? run.failed_at + ": " + run.failure->message : std::string{ "no failure" }; };
                return std::format("it ends with {} instead of {}", end_of(other), end_of(first));
            }
            if (first.requests != other.requests)
            {
                return "it makes other requests";
            }
            if (first.signals != other.signals)
            {
                return "it sets other signals";
            }
            if (first.events != other.events)
            {
                return "it raises other events";
            }
            return std::nullopt;
        }
    } // namespace

    std::vector<std::string> check_info(const model::model_info& info)
    {
        std::vector<std::string> broken;
        if (info.name.empty() || info.version.empty() || info.description.empty())
        {
            broken.emplace_back("the info lacks a name, a version or a description");
        }
        if (info.create == nullptr)
        {
            broken.emplace_back("the info has no create function");
        }
        if (info.parameters_schema.empty())
        {
            return broken;
        }
        const auto schema = simulation::parse_parameter_schema(info.parameters_schema);
        if (!schema)
        {
            broken.push_back(std::format("the schema doesn't parse: {}", schema.error().message));
            return broken;
        }
        // The defaults as a host setup's block would have them
        const std::string defaults = simulation::validate_parameters(*schema, "", "parameters").effective_yaml;
        for (const simulation::diagnostic& diagnostic :
             simulation::validate_parameters(*schema, defaults, "parameters").diagnostics)
        {
            broken.push_back(std::format("a default is invalid: {}: {}", diagnostic.path, diagnostic.message));
        }
        if (const auto parameters = model::parameter_node::parse(defaults); !parameters)
        {
            broken.push_back(std::format("the defaults can't be read: {}", parameters.error().message));
        }
        return broken;
    }

    std::vector<std::string> check_conformance(const model::model_info& info, const conformance_case& run)
    {
        std::vector<std::string> broken;
        const auto add = [&](std::string what) { broken.push_back(std::format("{}: {}", run.name, what)); };

        const transcript first = run_of(info, run, run.options);
        if (first.failure && (!run.may_fail || is_exception(*first.failure)))
        {
            add(std::format("fails at {}: {}", first.failed_at, first.failure->message));
        }
        if (!first.steps.empty())
        {
            model::vehicle_state initial = run.options.initial;
            initial.time_ns = 0;
            if (first.steps.front().state != initial)
            {
                add("advance 0 doesn't return the initial state unchanged");
            }
        }

        // With other moments: a start later, and a wait now and then
        bench_options slow = run.options;
        slow.before_call = [calls = 0]() mutable
        {
            if (calls++ % 10 == 0)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{ calls == 1 ? 20 : 2 });
            }
        };
        if (const auto found = difference(first, run_of(info, run, slow), true))
        {
            add(std::format("not the same at another speed of the wall clock: {}", *found));
        }

        bench_options layered = run.options;
        layered.enabled_layers = first.layers;
        if (const auto found = difference(first, run_of(info, run, layered), false))
        {
            add(std::format("not the same with its debug layers enabled: {}", *found));
        }
        return broken;
    }
} // namespace avis::driver_host::model_testing
