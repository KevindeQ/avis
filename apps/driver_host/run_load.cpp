#include "driver_host/run_load.h"

#include "driver_host/model_conversions.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/simulation/parameter_schema.h"
#include "avis/simulation/run_files_protocol.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"

#include <algorithm>
#include <exception>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace control = network::protocol::host;
        namespace wh = network::protocol::world_host;
        using control::load_status;
        using network::keys::world_method;

        // One load, step by step. A step returns false when it failed; the reply says why.
        class loader
        {
        public:
            loader(const run_binding& binding, control::load_request request, const load_environment& environment) :
                request_{ std::move(request) },
                environment_{ environment },
                run_{ std::make_unique<loaded_run>(loaded_run{
                    .binding = binding,
                    .world = { *environment.session, binding.session_id, request_.world_id, environment.stop },
                    .host_index = request_.host_index,
                    .timestep_ns = request_.timestep_ns,
                    .step_count = request_.step_count,
                    .vehicle_entity = request_.vehicle_entity,
                    .initial_state = request_.initial_state,
                    .last_state = request_.initial_state }) }
            {}

            load_outcome run() &&
            {
                if (!read_setup() || !find_model() || !check_parameters() || !create_model() || !reset_model() ||
                    !register_vehicle() || !subscribe() || !declare())
                {
                    return { .reply = std::move(reply_) };
                }
                describe_run();
                return { .reply = std::move(reply_), .run = std::move(run_) };
            }

        private:
            bool fail(const load_status status, std::string message)
            {
                reply_.status = status;
                reply_.message = std::move(message);
                return false;
            }

            // ---- Diagnostics

            void add(const std::vector<simulation::diagnostic>& diagnostics)
            {
                for (const simulation::diagnostic& d : diagnostics)
                {
                    reply_.diagnostics.push_back(simulation::to_protocol(d));
                }
            }

            void add(const std::vector<protocol::diagnostic>& diagnostics)
            {
                reply_.diagnostics.insert(reply_.diagnostics.end(), diagnostics.begin(), diagnostics.end());
            }

            void add_error(std::string path, std::string message)
            {
                reply_.diagnostics.push_back(
                    { .severity = protocol::severity::error, .path = std::move(path), .message = std::move(message) });
            }

            bool has_errors() const noexcept
            {
                return std::ranges::any_of(
                    reply_.diagnostics,
                    [](const protocol::diagnostic& d) { return d.severity == protocol::severity::error; });
            }

            // ---- The steps

            bool read_setup()
            {
                simulation::load_result<simulation::host_setup> parsed =
                    simulation::parse_host_setup(request_.host_setup, "host setup", "host");
                add(parsed.diagnostics);
                if (!parsed.value)
                {
                    return fail(load_status::invalid_setup, "the host setup doesn't parse");
                }
                run_->setup = std::move(*parsed.value);
                const simulation::host_setup& setup = run_->setup;

                const std::size_t mesh_bytes =
                    request_.contact_mesh.size() + (request_.display_model ? request_.display_model->size() : 0);
                add(simulation::validate_host_setup(setup, mesh_bytes, parsed.locations, "host"));
                if (request_.contact_mesh.empty())
                {
                    add_error("host.vehicle.contact_mesh", "the load has no contact mesh");
                }
                if (setup.vehicle.display_model && !request_.display_model)
                {
                    add_error("host.vehicle.display_model", "the load doesn't have the display model");
                }
                simulation::sensor_mapping sensors = simulation::to_sensor_subscriptions(setup.sensors, "host");
                add(sensors.diagnostics);
                run_->subscriptions = std::move(sensors.sensors);

                // What the Workbench passed on from the World
                if (request_.timestep_ns <= 0)
                {
                    add_error({}, "the timestep must be a positive duration");
                }
                if (auto frame = from_protocol(request_.run_frame))
                {
                    frame_ = *frame;
                }
                else
                {
                    add_error({}, std::move(frame).error().message);
                }
                const protocol::pose& initial = request_.initial_state.pose;
                if (!initial.position.allFinite() || !initial.orientation.coeffs().allFinite() ||
                    std::abs(initial.orientation.squaredNorm() - 1.0f) > 1e-3f)
                {
                    add_error({}, "the initial pose must be a finite position with a unit quaternion");
                }
                return !has_errors() || fail(load_status::invalid_setup, "the host setup or the load is invalid");
            }

            bool find_model()
            {
                const std::string& name = run_->setup.model.name;
                info_ = environment_.models->find(name);
                if (info_ != nullptr)
                {
                    return true;
                }
                std::string message = std::format("'{}' isn't a model of this Driver Host", name);
                add_error("host.model.name", message);
                return fail(load_status::model_not_found, std::move(message));
            }

            bool check_parameters()
            {
                simulation::parameter_schema schema; // empty: a model without parameters
                if (!info_->parameters_schema.empty())
                {
                    auto parsed = simulation::parse_parameter_schema(info_->parameters_schema);
                    if (!parsed)
                    {
                        return fail(
                            load_status::load_failed,
                            std::format("the schema of '{}' is malformed: {}", info_->name, parsed.error().message));
                    }
                    schema = std::move(*parsed);
                }
                simulation::parameter_validation validation =
                    simulation::validate_parameters(schema, run_->setup.model.parameters, "host.model.parameters");
                add(validation.diagnostics);
                if (simulation::has_errors(validation.diagnostics))
                {
                    return fail(
                        load_status::invalid_parameters, std::format("invalid parameters of '{}'", info_->name));
                }
                auto parameters = model::parameter_node::parse(validation.effective_yaml);
                if (!parameters)
                {
                    return fail(load_status::load_failed, std::move(parameters).error().message);
                }
                parameters_ = std::move(*parameters);
                reply_.effective_parameters = std::move(validation.effective_yaml);
                return true;
            }

            bool create_model()
            {
                const output_interfaces& output = environment_.output;
                output.steps->start_run(run_->binding.host_id, run_->host_index, run_->vehicle_entity);
                output.steps->enable_layers(environment_.enabled_layers);
                run_->client =
                    std::make_unique<zenoh_world_client>(run_->world, *environment_.tiles, run_->binding.host_id);
                run_->context = std::make_unique<model::context>(
                    model::context_interfaces{ .world = *run_->client,
                                               .privileged = *run_->client,
                                               .belief = *output.belief,
                                               .debug = *output.debug,
                                               .signals = *output.signals,
                                               .events = *output.events,
                                               .log = log::get(std::format("model.{}", info_->name)) },
                    model::run_facts{ .seed = request_.random_seed,
                                      .timestep_ns = request_.timestep_ns,
                                      .actuation_delay_steps = run_->setup.actuation_delay,
                                      .frame = frame_,
                                      .route = request_.route,
                                      .suggested_thread_count = environment_.suggested_thread_count });
                try
                {
                    run_->model = info_->create(*run_->context, parameters_);
                }
                catch (...)
                {
                    return model_failed("couldn't be created", make_error(std::current_exception()).message);
                }
                return run_->model != nullptr || model_failed("couldn't be created", "it gave no instance");
            }

            bool reset_model()
            {
                try
                {
                    const auto reset = run_->model->reset(from_protocol(request_.initial_state));
                    return reset.has_value() || model_failed("failed in reset", reset.error().message);
                }
                catch (...)
                {
                    return model_failed("failed in reset", make_error(std::current_exception()).message);
                }
            }

            bool register_vehicle()
            {
                const simulation::privileged_settings& privileged = run_->setup.privileged;
                const auto reply = run_->world.ask<wh::register_vehicle_reply>(
                    world_method::register_vehicle,
                    wh::register_vehicle_request{ .host_id = run_->binding.host_id,
                                                  .world_host_api_major = network::world_host_api.major,
                                                  .world_host_api_minor = network::world_host_api.minor,
                                                  .contact_mesh = std::move(request_.contact_mesh),
                                                  .display_model = std::move(request_.display_model),
                                                  .privileged = { .world_geometry = privileged.world_geometry,
                                                                  .ideal_objects = privileged.ideal_objects } });
                if (!reply)
                {
                    return unanswered("register_vehicle", reply.error());
                }
                add(reply->diagnostics);
                switch (reply->status)
                {
                case wh::register_status::ok:
                    break;
                case wh::register_status::version_mismatch:
                    return refused(
                        std::format(
                            "its World-host API isn't compatible with the host's, {}.{}",
                            network::world_host_api.major,
                            network::world_host_api.minor));
                case wh::register_status::not_expected:
                    return refused(std::format("'{}' isn't expected to register now", run_->binding.host_id));
                case wh::register_status::invalid_mesh:
                    return refused("a mesh of the vehicle is invalid");
                }
                if (reply->vehicle_entity != run_->vehicle_entity)
                {
                    return fail(
                        load_status::load_failed,
                        std::format(
                            "{} registered the vehicle as entity {:#x}, but the load says {:#x}",
                            run_->world.world_id(),
                            reply->vehicle_entity,
                            run_->vehicle_entity));
                }
                return true;
            }

            bool subscribe()
            {
                auto reply = run_->world.ask<wh::subscribe_reply>(
                    world_method::subscribe,
                    wh::subscribe_request{ .host_id = run_->binding.host_id, .sensors = run_->subscriptions });
                if (!reply)
                {
                    return unanswered("subscribe", reply.error());
                }
                add(reply->diagnostics);
                if (reply->status != wh::subscribe_status::ok)
                {
                    return refused("the sensors can't be subscribed");
                }
                if (!std::ranges::equal(
                        reply->sensors,
                        run_->subscriptions,
                        std::ranges::equal_to{},
                        &wh::subscribed_sensor::name,
                        &wh::sensor_subscription::name))
                {
                    return fail(
                        load_status::load_failed,
                        std::format("{} answered for other sensors than the host's", run_->world.world_id()));
                }
                run_->sensors = std::move(reply->sensors);
                std::vector<model::sensor_info> infos;
                infos.reserve(run_->sensors.size());
                for (std::size_t i = 0; i < run_->sensors.size(); ++i)
                {
                    add(run_->sensors[i].diagnostics);
                    infos.push_back(to_sensor_info(run_->subscriptions[i], run_->sensors[i]));
                }
                run_->context->set_sensors(std::move(infos));
                return true;
            }

            // The samples' subscribers and the stream's publishers, before the first step
            bool declare()
            {
                network::session& session = *environment_.session;
                auto samples = sample_receiver::start(session, run_->world.world_id(), run_->sensors);
                if (!samples)
                {
                    return fail(
                        load_status::load_failed,
                        std::format("the sensors can't be received: {}", samples.error().message));
                }
                run_->samples = std::move(*samples);
                auto stream = scene_stream::create(session, run_->binding);
                if (!stream)
                {
                    return fail(
                        load_status::load_failed,
                        std::format("the scene stream can't be published: {}", stream.error().message));
                }
                run_->stream.emplace(std::move(*stream));
                if (run_->sensors.empty())
                {
                    return true;
                }
                // A sample published before its subscriber's declaration reaches the World is lost. A request travels
                // behind the declarations, so once it's answered they have arrived (02 §1). It isn't the model's, so
                // it isn't counted.
                const auto reply = run_->world.ask<wh::world_info_reply>(
                    world_method::world_info, wh::world_info_request{ .prefix = { .host_id = run_->binding.host_id } });
                return reply.has_value() || unanswered("world_info", reply.error());
            }

            void describe_run()
            {
                for (std::size_t i = 0; i < run_->sensors.size(); ++i)
                {
                    const wh::sensor_subscription& subscription = run_->subscriptions[i];
                    const wh::subscribed_sensor& sensor = run_->sensors[i];
                    reply_.sensors.push_back(
                        { .name = sensor.name,
                          .sensor_id = sensor.sensor_id,
                          .key = sensor.key,
                          .kind = subscription.kind,
                          .model = subscription.model,
                          .effective_parameters = sensor.effective_parameters,
                          .calibration = sensor.calibration });
                }
                if (run_->setup.privileged.ideal_objects)
                {
                    reply_.privileged.emplace_back("ideal_objects");
                }
                if (run_->setup.privileged.world_geometry)
                {
                    reply_.privileged.emplace_back("world_geometry");
                }
            }

            // ---- Failures

            bool model_failed(const std::string_view what, const std::string_view why)
            {
                return fail(load_status::load_failed, std::format("the model '{}' {}: {}", info_->name, what, why));
            }

            bool refused(const std::string_view why)
            {
                return fail(
                    load_status::world_refused, std::format("{} refused the host: {}", run_->world.world_id(), why));
            }

            bool unanswered(const std::string_view request, const error& failure)
            {
                return fail(
                    load_status::load_failed,
                    std::format("{} didn't answer {}: {}", run_->world.world_id(), request, failure.message));
            }

            control::load_request request_;
            const load_environment& environment_;
            control::load_reply reply_;
            std::unique_ptr<loaded_run> run_;
            const model::model_info* info_ = nullptr;
            model::run_frame frame_;
            model::parameter_node parameters_;
        };
    } // namespace

    load_outcome
        load_run(const run_binding& binding, control::load_request request, const load_environment& environment)
    {
        return loader{ binding, std::move(request), environment }.run();
    }
} // namespace avis::driver_host
