#include "world/step_executor.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/scene/assets/asset_cache.h"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace control = network::protocol::world;
        namespace wh = network::protocol::world_host;

        protocol::diagnostic error_diagnostic(std::string message)
        {
            return { .severity = protocol::severity::error, .message = std::move(message) };
        }
    } // namespace

    struct step_executor::run_state
    {
        loaded_run loaded;
        std::string session_id;

        struct host
        {
            std::optional<registered_vehicle> vehicle;
            bool subscribed = false;
            std::vector<run_sensor> sensors;
        };
        std::vector<host> hosts; // as loaded.hosts

        std::optional<double> active_radius_m;
        std::optional<double> far_radius_m;
        bool registration_closed = false;

        run_state(loaded_run run, std::string session) : loaded{ std::move(run) }, session_id{ std::move(session) }
        {
            hosts.resize(loaded.hosts.size());
        }

        std::size_t find(const std::string_view host_id) const noexcept
        {
            for (std::size_t i = 0; i < loaded.hosts.size(); ++i)
            {
                if (loaded.hosts[i].request.host_id == host_id)
                {
                    return i;
                }
            }
            return loaded.hosts.size();
        }

        bool every_host_subscribed() const noexcept
        {
            return std::ranges::all_of(hosts, [](const host& h) { return h.vehicle.has_value() && h.subscribed; });
        }
    };

    result<std::unique_ptr<step_executor>> step_executor::create(
        threading::thread_pool& pool,
        tile_source& tiles,
        tile_residency& residency,
        const sensors::sensor_model_registry& sensor_models,
        scene::asset_cache& cache,
        step_executor_options options)
    {
        std::unique_ptr<step_executor> executor{ new step_executor{
            tiles, residency, sensor_models, cache, std::move(options) } };
        auto queue = work_queue::start(pool, "step executor");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        executor->queue_ = std::move(*queue);
        return executor;
    }

    step_executor::step_executor(
        tile_source& tiles,
        tile_residency& residency,
        const sensors::sensor_model_registry& sensor_models,
        scene::asset_cache& cache,
        step_executor_options options) :
        tiles_{ tiles },
        residency_{ residency },
        sensor_models_{ sensor_models },
        cache_{ cache },
        options_{ std::move(options) }
    {}

    step_executor::~step_executor()
    {
        if (queue_)
        {
            queue_->stop();
        }
        (void)wait_first_active_set();
        if (!options_.mesh_directory.empty())
        {
            std::error_code ignored;
            std::filesystem::remove_all(options_.mesh_directory, ignored);
        }
    }

    // ---- load (05 §4 steps 1–5)

    void step_executor::load(std::string session_id, control::load_request request, load_completion done)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            loading_ = true;
            operation_start_ = std::chrono::steady_clock::now();
        }
        queue_->post(
            [this, session_id = std::move(session_id), request = std::move(request), done = std::move(done)]() mutable
            { run_load(std::move(session_id), std::move(request), std::move(done)); });
    }

    void step_executor::run_load(std::string session_id, control::load_request request, load_completion done)
    {
        // A restart: the store's ensure_active must finish before the world is opened again
        (void)wait_first_active_set();
        {
            const std::scoped_lock lock{ mutex_ };
            run_.reset();
        }

        const load_environment environment{ .worlds = options_.worlds,
                                            .gpu_supported = options_.gpu_supported,
                                            .gpu_missing = options_.gpu_missing };
        load_outcome outcome = load_run(request, environment, residency_, tiles_);
        {
            const std::scoped_lock lock{ mutex_ };
            if (outcome.run)
            {
                run_ = std::make_unique<run_state>(std::move(*outcome.run), std::move(session_id));
            }
            loading_ = false;
        }
        done(std::move(outcome.reply));
    }

    // ---- register_vehicle (02a §3.1)

    wh::register_vehicle_reply step_executor::register_vehicle(wh::register_vehicle_request request)
    {
        const std::scoped_lock lock{ mutex_ };
        const auto refuse = [](const wh::register_status status, std::string message)
        {
            return wh::register_vehicle_reply{ .status = status,
                                               .diagnostics = { error_diagnostic(std::move(message)) } };
        };
        if (!run_)
        {
            return refuse(wh::register_status::not_expected, "no run is loaded");
        }
        if (run_->registration_closed)
        {
            return refuse(wh::register_status::not_expected, "step 0 has run: the run's vehicles are fixed");
        }
        const std::size_t index = run_->find(request.host_id);
        if (index == run_->hosts.size())
        {
            return refuse(
                wh::register_status::not_expected, std::format("the run doesn't have the host '{}'", request.host_id));
        }
        if (request.world_host_api_major != network::world_host_api.major)
        {
            return refuse(
                wh::register_status::version_mismatch,
                std::format(
                    "the host speaks the World–host API {}.{}, this World {}.{}",
                    request.world_host_api_major,
                    request.world_host_api_minor,
                    network::world_host_api.major,
                    network::world_host_api.minor));
        }

        registration_outcome outcome = register_vehicle_meshes(
            request,
            cache_,
            { .contact_mesh_budget = options_.contact_mesh_budget, .mesh_directory = options_.mesh_directory });
        if (!outcome.vehicle)
        {
            return std::move(outcome.reply);
        }
        run_state::host& host = run_->hosts[index];
        host.vehicle = std::move(outcome.vehicle);
        host.subscribed = false; // a registration starts the host's again
        host.sensors.clear();
        run_->active_radius_m.reset();
        run_->far_radius_m.reset();
        outcome.reply.vehicle_entity = run_->loaded.hosts[index].vehicle;
        log::get("world")->info(
            "host {} registered its vehicle ({} contact triangles)",
            request.host_id,
            host.vehicle->contact_mesh.triangle_count());
        return std::move(outcome.reply);
    }

    // ---- subscribe (02a §4.5)

    wh::subscribe_reply step_executor::subscribe(wh::subscribe_request request)
    {
        const std::scoped_lock lock{ mutex_ };
        const auto refuse = [](std::string message)
        {
            return wh::subscribe_reply{ .status = wh::subscribe_status::refused,
                                        .diagnostics = { error_diagnostic(std::move(message)) } };
        };
        if (!run_)
        {
            return refuse("no run is loaded");
        }
        if (run_->registration_closed)
        {
            return refuse("step 0 has run: subscriptions are fixed for the run (D-232)");
        }
        const std::size_t index = run_->find(request.host_id);
        if (index == run_->hosts.size())
        {
            return refuse(std::format("the run doesn't have the host '{}'", request.host_id));
        }
        run_state::host& host = run_->hosts[index];
        if (!host.vehicle)
        {
            return refuse(std::format("the host '{}' subscribes before registering its vehicle", request.host_id));
        }

        const run_host& loaded = run_->loaded.hosts[index];
        subscription_outcome outcome = subscribe_sensors(
            request,
            { .session_id = run_->session_id,
              .world_id = options_.world_id,
              .host_id = request.host_id,
              .host_seed = loaded.seed,
              .step_ns = run_->loaded.timestep_ns,
              .registry = &sensor_models_,
              .world = &run_->loaded.manifest });
        if (outcome.reply.status != wh::subscribe_status::ok)
        {
            host.subscribed = false;
            host.sensors.clear();
            return std::move(outcome.reply);
        }
        host.sensors = std::move(outcome.sensors);
        host.subscribed = true;
        log::get("world")->info("host {} subscribed {} sensors", request.host_id, host.sensors.size());
        if (run_->every_host_subscribed())
        {
            fix_active_radius(*run_);
        }
        return std::move(outcome.reply);
    }

    // ---- R, R_far and the first active sets (05 §4 step 7, §5.2)

    void step_executor::fix_active_radius(run_state& run)
    {
        std::vector<double> lidars;
        std::vector<double> cameras;
        std::vector<active_centre> centres;
        for (std::size_t i = 0; i < run.hosts.size(); ++i)
        {
            centres.push_back({ .position = run.loaded.hosts[i].initial_state.pose.position });
            for (const run_sensor& sensor : run.hosts[i].sensors)
            {
                if (sensor.pose_binding == wh::pose_binding::world)
                {
                    centres.push_back({ .position = sensor.mount.position });
                }
                if (!sensor.radius_m)
                {
                    continue;
                }
                (sensor.kind == wh::sensor_kind::camera ? cameras : lidars).push_back(*sensor.radius_m);
            }
        }
        std::optional<double> setup_radius;
        if (const auto* metres = std::get_if<double>(&run.loaded.setup.active_radius))
        {
            setup_radius = *metres;
        }
        run.active_radius_m = active_radius(lidars, cameras, setup_radius);
        if (!cameras.empty())
        {
            run.far_radius_m = *std::ranges::max_element(cameras);
        }
        log::get("world")->info(
            "every host has subscribed: R = {} m{}",
            *run.active_radius_m,
            run.far_radius_m ? std::format(", R_far = {} m", *run.far_radius_m) : std::string{});

        // A subscription again before step 0 waits for the previous first active sets
        (void)wait_first_active_set();
        residency_.set_active_radius(*run.active_radius_m);
        {
            const std::scoped_lock lock{ active_mutex_ };
            active_pending_ = true;
            active_result_ = {};
        }
        residency_.ensure_active(
            centres,
            [this](result<void> outcome)
            {
                if (!outcome)
                {
                    log::get("world")->error("the first active sets didn't load: {}", outcome.error().message);
                }
                {
                    const std::scoped_lock lock{ active_mutex_ };
                    active_pending_ = false;
                    active_result_ = std::move(outcome);
                }
                active_changed_.notify_all();
            });
    }

    result<void> step_executor::wait_first_active_set()
    {
        std::unique_lock lock{ active_mutex_ };
        active_changed_.wait(lock, [this] { return !active_pending_; });
        return active_result_;
    }

    // ---- The step (task 19.9)

    void step_executor::not_yet(control::step_request request, step_completion done)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            if (run_)
            {
                run_->registration_closed = true; // step 0 has started
            }
        }
        done(
            control::step_result{ .step_index = request.step_index,
                                  .status = control::step_status::world_fault,
                                  .fault = { .message = "this World can't step yet (task 19.9)" } });
    }

    void step_executor::step(control::step_request request, step_completion done)
    {
        not_yet(request, std::move(done));
    }

    void step_executor::resume(control::step_request request, step_completion done)
    {
        not_yet(request, std::move(done));
    }

    void step_executor::replay(control::step_request request, step_completion done)
    {
        not_yet(request, std::move(done));
    }

    // ---- unload (02 §5.7)

    void step_executor::unload()
    {
        (void)wait_first_active_set();
        const std::scoped_lock lock{ mutex_ };
        run_.reset();
    }

    bool step_executor::hosts_ready() const
    {
        const std::scoped_lock lock{ mutex_ };
        return run_ != nullptr && run_->every_host_subscribed();
    }

    run_progress step_executor::progress() const
    {
        const std::scoped_lock lock{ mutex_ };
        run_progress progress{ .phase = protocol::world_phase::loading };
        if (loading_)
        {
            progress.phase_elapsed_ms =
                static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now() - operation_start_)
                                               .count());
        }
        return progress;
    }

    std::optional<run_summary> step_executor::summary() const
    {
        const std::scoped_lock lock{ mutex_ };
        if (!run_)
        {
            return std::nullopt;
        }
        run_summary summary{ .step_count = run_->loaded.step_count,
                             .frame = run_->loaded.frame,
                             .active_radius_m = run_->active_radius_m,
                             .far_radius_m = run_->far_radius_m,
                             .registration_closed = run_->registration_closed };
        for (std::size_t i = 0; i < run_->hosts.size(); ++i)
        {
            const run_state::host& host = run_->hosts[i];
            const run_host& loaded = run_->loaded.hosts[i];
            summary.hosts.push_back(
                { .host_id = loaded.request.host_id,
                  .vehicle = loaded.vehicle,
                  .initial_state = loaded.initial_state,
                  .registered = host.vehicle.has_value(),
                  .subscribed = host.subscribed,
                  .contact_triangles = host.vehicle ? host.vehicle->contact_mesh.triangle_count() : 0,
                  .privileged = host.vehicle ? host.vehicle->privileged : wh::privileged_switches{},
                  .sensors = host.sensors });
        }
        return summary;
    }
} // namespace avis::world
