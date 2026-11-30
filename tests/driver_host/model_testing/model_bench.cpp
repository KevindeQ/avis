#include "driver_host/model_testing/model_bench.h"

#include "driver_host/model_conversions.h"

#include "avis/log.h"
#include "avis/network/protocol/world_host/vehicle_report.h"
#include "avis/simulation/parameter_schema.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <exception>
#include <format>
#include <utility>

namespace avis::driver_host::model_testing
{
    namespace
    {
        namespace wh = network::protocol::world_host;

        constexpr std::string_view exception_prefix = "threw: ";

        std::unexpected<error> broken(std::string message)
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration, std::move(message)) };
        }

        // As the host does (run_load.cpp)
        result<model::parameter_node> parameters_of(const model::model_info& info, const std::string& block)
        {
            simulation::parameter_schema schema;
            if (!info.parameters_schema.empty())
            {
                auto parsed = simulation::parse_parameter_schema(info.parameters_schema);
                if (!parsed)
                {
                    return std::unexpected{ std::move(parsed).error() };
                }
                schema = std::move(*parsed);
            }
            const simulation::parameter_validation validation =
                simulation::validate_parameters(schema, block, "host.model.parameters");
            for (const simulation::diagnostic& diagnostic : validation.diagnostics)
            {
                if (diagnostic.severity == simulation::diagnostic_severity::error)
                {
                    return broken(std::format("{}: {}", diagnostic.path, diagnostic.message));
                }
            }
            return model::parameter_node::parse(validation.effective_yaml);
        }
    } // namespace

    model_bench::model_bench(
        const model::model_info& info, fake_world& world, bench_options options, scripted_samples samples) :
        info_{ info },
        world_{ world },
        options_{ std::move(options) },
        samples_{ std::move(samples) },
        output_{ options_.enabled_layers },
        context_{ model::context_interfaces{ .world = world,
                                             .privileged = world,
                                             .belief = output_.belief,
                                             .debug = output_.belief,
                                             .signals = output_.signals,
                                             .events = output_.events,
                                             .log = log::get(std::format("model.{}", info.name)) },
                  model::run_facts{ .seed = options_.seed,
                                    .timestep_ns = options_.timestep_ns,
                                    .actuation_delay_steps = options_.actuation_delay_steps,
                                    .frame = world.description().run_frame,
                                    .route = world.assigned_route(),
                                    .suggested_thread_count = options_.suggested_thread_count } },
        state_{ options_.initial }
    {
        state_.time_ns = 0;
    }

    result<void> model_bench::call(const std::function<result<void>()>& model_call) const
    {
        if (options_.before_call)
        {
            options_.before_call();
        }
        try
        {
            return model_call();
        }
        catch (const std::exception& thrown)
        {
            return broken(std::format("{}{}", exception_prefix, thrown.what()));
        }
        catch (...)
        {
            return broken(std::format("{}not a std::exception", exception_prefix));
        }
    }

    result<void> model_bench::load()
    {
        const auto parameters = parameters_of(info_, options_.parameters);
        if (!parameters)
        {
            return std::unexpected{ parameters.error() };
        }
        world_.set_registered(false);
        world_.begin_phase(0);
        auto created = call(
            [&]() -> result<void>
            {
                model_ = info_.create(context_, *parameters);
                return model_ ? result<void>{} : broken("created no instance");
            });
        if (!created)
        {
            return created;
        }
        auto reset = call([&] { return model_->reset(state_); });
        if (reset)
        {
            world_.set_registered(true);
            context_.set_sensors(samples_.infos());
        }
        return reset;
    }

    result<void> model_bench::advance(const model::advance_input& input)
    {
        result<model::vehicle_state> state{};
        auto advanced = call(
            [&]() -> result<void>
            {
                state = model_->advance(input);
                return state ? result<void>{} : std::unexpected{ state.error() };
            });
        if (!advanced)
        {
            return advanced;
        }
        const auto violation = wh::check_vehicle_report(
            to_protocol(*state),
            { .step_index = input.step_index,
              .simulation_time_ns = input.time_ns,
              .delta_time_ns = input.delta_time_ns,
              .previous = to_protocol(state_) });
        if (violation)
        {
            return broken(*violation);
        }
        state_ = *state;
        return {};
    }

    result<bench_step> model_bench::step()
    {
        REQUIRE(model_ != nullptr);
        const std::uint64_t k = next_step_++;
        const std::int64_t time_ns = static_cast<std::int64_t>(k) * options_.timestep_ns;
        output_.start_step(k);
        world_.begin_phase(k);
        auto done = advance(
            { .step_index = k,
              .time_ns = time_ns,
              .delta_time_ns = k == 0 ? std::int64_t{ 0 } : options_.timestep_ns });
        if (!done)
        {
            return std::unexpected{ std::move(done).error() };
        }

        world_.set_state(k, time_ns, state_.pose);
        const std::vector<model::contact> contacts =
            options_.contacts ? options_.contacts(k) : std::vector<model::contact>{};
        const auto samples = samples_.capture(k, state_);
        done = call(
            [&]
            {
                return model_->observe(
                    { .step_index = k,
                      .time_ns = time_ns,
                      .samples = samples,
                      .contacts = contacts,
                      .on_drivable = !options_.on_drivable || options_.on_drivable(k) });
            });
        if (!done)
        {
            return std::unexpected{ std::move(done).error() };
        }
        auto frames = output_.finish_step(k);
        if (!frames)
        {
            return std::unexpected{ std::move(frames).error() };
        }
        return bench_step{ .step = k, .state = state_, .frames = std::move(*frames) };
    }

    bool is_exception(const error& failure) noexcept
    {
        return failure.message.starts_with(exception_prefix);
    }

    model::vehicle_state start_of(const model::route& route)
    {
        REQUIRE(route.poses.size() > 1);
        const auto after = std::ranges::upper_bound(route.poses, std::int64_t{ 0 }, {}, &model::timed_pose::time_ns);
        REQUIRE(after != route.poses.begin());
        REQUIRE(after != route.poses.end());
        const model::timed_pose& a = *(after - 1);
        const model::timed_pose& b = *after;
        const double seconds = static_cast<double>(b.time_ns - a.time_ns) * 1e-9;
        const double share = static_cast<double>(-a.time_ns) * 1e-9 / seconds;
        model::vehicle_state state;
        state.pose.position = a.pose.position + share * (b.pose.position - a.pose.position);
        state.pose.orientation = a.pose.orientation.slerp(share, b.pose.orientation).normalized();
        const Eigen::Vector3d velocity = (b.pose.position - a.pose.position) / seconds;
        state.linear_velocity = state.pose.orientation.conjugate() * velocity;
        state.speed = state.linear_velocity.x();
        return state;
    }
} // namespace avis::driver_host::model_testing
