#include "world/step_executor.h"

#include "world/scene_publisher.h"
#include "world/step_faults.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/vehicle_report.h"
#include "avis/scene/assets/asset_cache.h"

#include <algorithm>
#include <exception>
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
        using clock = std::chrono::steady_clock;

        protocol::diagnostic error_diagnostic(std::string message)
        {
            return { .severity = protocol::severity::error, .message = std::move(message) };
        }

        std::string_view phase_name(const protocol::world_phase phase) noexcept
        {
            switch (phase)
            {
            case protocol::world_phase::loading:
                return "loading";
            case protocol::world_phase::actors:
                return "actors";
            case protocol::world_phase::advance:
                return "advance";
            case protocol::world_phase::compose:
                return "compose";
            case protocol::world_phase::contacts:
                return "contacts";
            case protocol::world_phase::sensors:
                return "sensors";
            case protocol::world_phase::observe:
                return "observe";
            case protocol::world_phase::publishing:
                return "publishing";
            }
            return "unknown";
        }

        void publish_frame(scene_sink& sink, const scene_frame& frame)
        {
            if (frame.objects_of)
            {
                sink.publish_objects(*frame.objects_of, frame.frame.span());
            }
            else
            {
                sink.publish(frame.channel, frame.frame.span());
            }
        }

        std::uint64_t microseconds_between(const clock::time_point from, const clock::time_point to) noexcept
        {
            return static_cast<std::uint64_t>(
                std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(to - from).count()));
        }
    } // namespace

    // What step 0 wired the run to (step_wiring.h). The channels go before the coordinator, whose phases they
    // complete.
    struct step_executor::run_outputs
    {
        std::vector<wired_host> hosts;
        std::unique_ptr<host_coordinator> coordinator;
        std::vector<std::unique_ptr<host_channel>> channels;
        scene_publisher publisher;
        std::unique_ptr<scene_sink> scene;
        std::unique_ptr<sample_sink> samples;
        std::unique_ptr<contact_stage> contacts; // null: none
        std::unique_ptr<sensor_stage> sensors; // null: none
        std::unique_ptr<capture_stage> captures; // null: none
    };

    // The step in progress, or the faulted one that a resume completes
    struct step_executor::step_context
    {
        control::step_request request;
        step_completion done; // empty once a fault has answered; a resume gives a new one
        bool replaying = false; // a retry of the last committed step

        std::vector<actor_state> actors;
        std::vector<wh::advance_reply> advance_replies;
        std::shared_ptr<const composed_state> state; // k, once composed
        sensor_step sensors;
        std::vector<wh::observe_request> observes;

        // The World's phase timings (diagnostics only)
        std::vector<protocol::phase_timing> timings;
        protocol::world_phase phase = protocol::world_phase::loading;
        clock::time_point phase_start = clock::now();

        void close_phase(const clock::time_point now)
        {
            timings.push_back(
                { .name = std::string{ phase_name(phase) }, .microseconds = microseconds_between(phase_start, now) });
        }
    };

    // The last committed step, for replay (02 §7.2 rule 2)
    struct retry_cache
    {
        control::step_result result;
        std::vector<scene_frame> scene;
        std::vector<produced_sample> samples;
        std::vector<wh::observe_request> observes;
    };

    struct step_executor::run_state
    {
        std::shared_ptr<const loaded_run> shared; // also the request handlers' (run_view)
        const loaded_run& loaded;
        std::string session_id;
        std::uint64_t id = 0; // which load

        struct host
        {
            std::shared_ptr<const registered_vehicle> vehicle;
            bool subscribed = false;
            std::vector<run_sensor> sensors;
        };
        std::vector<host> hosts; // as loaded.hosts

        std::optional<double> active_radius_m;
        std::optional<double> far_radius_m;
        bool registration_closed = false;

        // The steps
        std::unique_ptr<run_outputs> outputs; // from step 0
        std::uint64_t next_step = 0;
        std::unique_ptr<step_context> step; // in progress, or faulted
        std::optional<retry_cache> last; // next_step − 1's
        std::shared_ptr<const composed_state> committed; // next_step − 1's

        run_state(loaded_run run, std::string session, const std::uint64_t run_id) :
            shared{ std::make_shared<const loaded_run>(std::move(run)) },
            loaded{ *shared },
            session_id{ std::move(session) },
            id{ run_id }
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
            return std::ranges::all_of(hosts, [](const host& h) { return h.vehicle != nullptr && h.subscribed; });
        }
    };

    result<std::unique_ptr<step_executor>> step_executor::create(
        threading::thread_pool& pool,
        tile_source& tiles,
        tile_residency& residency,
        const sensors::sensor_model_registry& sensor_models,
        scene::asset_cache& cache,
        step_wiring& wiring,
        step_executor_options options)
    {
        std::unique_ptr<step_executor> executor{ new step_executor{
            tiles, residency, sensor_models, cache, wiring, std::move(options) } };
        auto queue = application::work_queue::start(pool, "step executor", "world");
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
        step_wiring& wiring,
        step_executor_options options) :
        tiles_{ tiles },
        residency_{ residency },
        sensor_models_{ sensor_models },
        cache_{ cache },
        wiring_{ wiring },
        options_{ std::move(options) }
    {}

    step_executor::~step_executor()
    {
        if (queue_)
        {
            queue_->stop();
        }
        (void)wait_first_active_set();
        {
            // The channels' completions after this find the queue stopped
            const std::scoped_lock lock{ mutex_ };
            run_.reset();
        }
        states_.clear();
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
            operating_ = true;
            phase_ = protocol::world_phase::loading;
            phase_start_ = clock::now();
        }
        queue_->post(
            [this, session_id = std::move(session_id), request = std::move(request), done = std::move(done)]() mutable
            { run_load(std::move(session_id), std::move(request), std::move(done)); });
    }

    void step_executor::run_load(std::string session_id, control::load_request request, load_completion done)
    {
        // A restart: the store's ensure_active must finish before the world is opened again
        (void)wait_first_active_set();
        std::unique_ptr<run_state> previous;
        {
            const std::scoped_lock lock{ mutex_ };
            previous = std::move(run_);
            publish_view(nullptr);
        }
        previous.reset(); // its channels and sinks, outside the lock
        states_.clear();

        if (options_.hashes != nullptr)
        {
            options_.hashes->begin_run();
        }
        const load_environment environment{ .worlds = options_.worlds,
                                            .gpu_supported = options_.gpu_supported && gpu_lost_.empty(),
                                            .gpu_missing = gpu_lost_.empty() ? options_.gpu_missing : gpu_lost_ };
        load_outcome outcome;
        try
        {
            outcome = load_run(request, environment, residency_, tiles_);
        }
        catch (const std::exception& e)
        {
            log::get("world")->error("the load threw: {}", e.what());
            outcome = {};
            outcome.reply = { .status = control::load_status::load_failed,
                              .message = std::format("internal_error: {}", e.what()) };
        }
        {
            const std::scoped_lock lock{ mutex_ };
            timings_ = {};
            if (outcome.run)
            {
                run_ = std::make_unique<run_state>(std::move(*outcome.run), std::move(session_id), ++run_count_);
                publish_view(run_.get());
            }
            operating_ = false;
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
        host.vehicle = std::make_shared<const registered_vehicle>(std::move(*outcome.vehicle));
        host.subscribed = false; // a registration starts the host's again
        host.sensors.clear();
        run_->active_radius_m.reset();
        run_->far_radius_m.reset();
        publish_view(run_.get());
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
        publish_view(&run);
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

    // ---- The step's frame: entry points, faults, phases

    void step_executor::step(control::step_request request, step_completion done)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            operating_ = true;
            phase_ = protocol::world_phase::loading;
            phase_start_ = clock::now();
            stream_published_ = 0;
            bytes_published_ = 0;
        }
        queue_->post([this, request, done = std::move(done)]() mutable { start_step(request, std::move(done)); });
    }

    void step_executor::resume(control::step_request request, step_completion done)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            operating_ = true;
            phase_start_ = clock::now();
        }
        queue_->post([this, request, done = std::move(done)]() mutable { start_resume(request, std::move(done)); });
    }

    void step_executor::replay(control::step_request request, step_completion done)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            operating_ = true;
            phase_ = protocol::world_phase::publishing;
            phase_start_ = clock::now();
            stream_published_ = 0;
            bytes_published_ = 0;
        }
        queue_->post([this, request, done = std::move(done)]() mutable { start_replay(request, std::move(done)); });
    }

    step_executor::run_state* step_executor::current_run(const std::uint64_t run_id) noexcept
    {
        // run_ changes only on this thread (load, unload) or before step 0 (registration, never during an operation)
        run_state* run = run_.get();
        return run != nullptr && run->id == run_id && run->step ? run : nullptr;
    }

    template<typename Stage>
    void step_executor::guarded(run_state& run, Stage&& stage)
    {
        try
        {
            std::forward<Stage>(stage)();
        }
        catch (const runtime_error& e)
        {
            fault(run, "the step failed", e.error());
        }
        catch (const std::exception& e)
        {
            fault(run, control::step_status::world_fault, {}, std::format("the step failed: {}", e.what()));
        }
        catch (...)
        {
            fault(run, control::step_status::world_fault, {}, "the step failed with an unknown exception");
        }
    }

    void step_executor::fault(run_state& run, const std::string_view what, const error& failure)
    {
        if (device_removed(failure))
        {
            gpu_lost_ = std::format("the GPU's device was removed ({}); the World must be restarted", failure.message);
        }
        fault(run, fault_status(failure), {}, std::format("{}: {}", what, failure.message));
    }

    void step_executor::fault(
        run_state& run, const control::step_status status, std::string host_id, std::string message)
    {
        if (!run.step)
        {
            // The step had ended (its completion threw)
            log::get("world")->error("after step {}: {}", run.next_step - 1, message);
            finish_operation();
            return;
        }
        step_context& step = *run.step;
        step.close_phase(clock::now());
        log::get("world")->warn(
            "step {}: {}{}",
            step.request.step_index,
            host_id.empty() ? std::string{} : std::format("host {}: ", host_id),
            message);
        step_completion done = std::move(step.done);
        step.done = nullptr;
        control::step_result result{ .step_index = step.request.step_index,
                                     .status = status,
                                     .fault = { .host_id = std::move(host_id), .message = std::move(message) } };
        // A silent host is a matter of timing, and its step may still complete
        if (!step.replaying && status != control::step_status::host_unresponsive &&
            status != control::step_status::host_lost)
        {
            record_step(run, step.sensors, {}, result);
        }
        if (step.replaying)
        {
            run.step.reset();
        }
        finish_operation();
        if (done)
        {
            done(std::move(result));
        }
    }

    // --record-hashes (record_hashes.h)
    void step_executor::record_step(
        const run_state& run,
        const sensor_step& sensors,
        const std::span<const scene_frame> scene,
        const control::step_result& result)
    {
        if (options_.hashes == nullptr)
        {
            return;
        }
        const auto sensor_name = [&](const std::string_view key)
        {
            for (std::size_t i = 0; i < run.hosts.size(); ++i)
            {
                for (const run_sensor& sensor : run.hosts[i].sensors)
                {
                    if (sensor.key == key)
                    {
                        return std::format("{}/{}", run.loaded.hosts[i].request.host_id, sensor.name);
                    }
                }
            }
            return std::string{ key };
        };
        std::vector<record_hashes::item> samples;
        for (const produced_sample& sample : sensors.samples)
        {
            samples.push_back({ .name = sensor_name(sample.key), .frame = sample.frame.span() });
        }
        std::vector<record_hashes::item> stream;
        for (const scene_frame& frame : scene)
        {
            stream.push_back(
                { .name = frame.objects_of ? std::format("objects/{}", *frame.objects_of) :
                                             std::string{ network::keys::to_string(frame.channel) },
                  .frame = frame.frame.span() });
        }
        options_.hashes->step(samples, stream, result);
    }

    void step_executor::finish_operation()
    {
        const std::scoped_lock lock{ mutex_ };
        operating_ = false;
    }

    void step_executor::enter_phase(run_state& run, const protocol::world_phase phase)
    {
        const clock::time_point now = clock::now();
        step_context& step = *run.step;
        step.close_phase(now);
        step.phase = phase;
        step.phase_start = now;
        const std::scoped_lock lock{ mutex_ };
        phase_ = phase;
        phase_start_ = now;
    }

    // ---- Step 0's wiring (step_wiring.h)

    result<void> step_executor::wire(run_state& run)
    {
        auto outputs = std::make_unique<run_outputs>();
        for (std::size_t i = 0; i < run.hosts.size(); ++i)
        {
            outputs->hosts.push_back(
                { .host = &run.loaded.hosts[i],
                  .vehicle = run.hosts[i].vehicle.get(),
                  .sensors = run.hosts[i].sensors });
        }
        const wired_run view{
            .session_id = run.session_id, .world_id = options_.world_id, .run = &run.loaded, .hosts = outputs->hosts
        };

        std::vector<coordinated_host> coordinated;
        for (std::size_t i = 0; i < run.hosts.size(); ++i)
        {
            auto channel = wiring_.host_channel_for(view, i, *queue_);
            if (!channel)
            {
                return std::unexpected{ std::move(channel).error() };
            }
            coordinated.push_back({ .host_id = run.loaded.hosts[i].request.host_id, .channel = channel->get() });
            outputs->channels.push_back(std::move(*channel));
        }
        outputs->coordinator = std::make_unique<host_coordinator>(std::move(coordinated));

        outputs->publisher = scene_publisher{ world_state{ view } };
        auto scene = wiring_.scene_sink_for(view);
        if (!scene)
        {
            return std::unexpected{ std::move(scene).error() };
        }
        outputs->scene = std::move(*scene);
        auto samples = wiring_.sample_sink_for(view);
        if (!samples)
        {
            return std::unexpected{ std::move(samples).error() };
        }
        outputs->samples = std::move(*samples);
        auto contacts = wiring_.contact_stage_for(view);
        if (!contacts)
        {
            return std::unexpected{ std::move(contacts).error() };
        }
        outputs->contacts = std::move(*contacts);
        auto sensors = wiring_.sensor_stage_for(view);
        if (!sensors)
        {
            return std::unexpected{ std::move(sensors).error() };
        }
        outputs->sensors = std::move(*sensors);
        auto captures = wiring_.capture_stage_for(view);
        if (!captures)
        {
            return std::unexpected{ std::move(captures).error() };
        }
        outputs->captures = std::move(*captures);

        const std::scoped_lock lock{ mutex_ };
        run.outputs = std::move(outputs);
        return {};
    }

    // ---- The step (05 §3)

    void step_executor::start_step(control::step_request request, step_completion done)
    {
        run_state* run = run_.get();
        const auto refuse = [&](const control::step_status status, std::string message)
        {
            finish_operation();
            log::get("world")->warn("step {}: {}", request.step_index, message);
            done(
                control::step_result{
                    .step_index = request.step_index, .status = status, .fault = { .message = std::move(message) } });
        };
        if (run == nullptr)
        {
            refuse(control::step_status::world_fault, "no run is loaded");
            return;
        }
        {
            const std::scoped_lock lock{ mutex_ };
            run->registration_closed = true; // step 0 has started (D-232)
        }
        if (request.step_index != run->next_step)
        {
            refuse(
                control::step_status::world_fault,
                std::format("step {} isn't the executor's next one, {}", request.step_index, run->next_step));
            return;
        }
        if (!run->outputs)
        {
            if (!run->every_host_subscribed())
            {
                refuse(control::step_status::not_ready, "not every host has registered and subscribed");
                return;
            }
        }
        run->step = std::make_unique<step_context>();
        run->step->request = request;
        run->step->done = std::move(done);
        journal_.begin_step(request.step_index);
        guarded(
            *run,
            [&]
            {
                if (!run->outputs)
                {
                    if (auto wired = wire(*run); !wired)
                    {
                        error failure = std::move(wired).error();
                        if (!device_removed(failure))
                        {
                            fault(
                                *run,
                                control::step_status::world_fault,
                                {},
                                std::format("the run's hosts and outputs couldn't be wired: {}", failure.message));
                            return;
                        }
                        fault(*run, "the run's hosts and outputs couldn't be wired", failure);
                        return;
                    }
                }
                ensure_active_set(*run);
            });
    }

    // 0. The active set around each vehicle's current pose (05 §3 prefetch); the step waits for it
    void step_executor::ensure_active_set(run_state& run)
    {
        // Step 0: the subscription started the first active sets
        (void)wait_first_active_set();
        std::vector<active_centre> centres;
        const std::shared_ptr<const composed_state> previous = states_.latest();
        for (std::size_t i = 0; i < run.hosts.size(); ++i)
        {
            centres.push_back(
                { .position = previous ? previous->vehicles[i].state.pose.position :
                                         run.loaded.hosts[i].initial_state.pose.position });
            for (const run_sensor& sensor : run.hosts[i].sensors)
            {
                if (sensor.pose_binding == wh::pose_binding::world)
                {
                    centres.push_back({ .position = sensor.mount.position });
                }
            }
        }
        const std::uint64_t run_id = run.id;
        residency_.ensure_active(
            centres,
            [this, run_id](result<void> outcome)
            {
                queue_->post([this, run_id, outcome = std::move(outcome)]() mutable
                             { after_active_set(run_id, std::move(outcome)); });
            });
    }

    void step_executor::after_active_set(const std::uint64_t run_id, result<void> outcome)
    {
        run_state* run = current_run(run_id);
        if (run == nullptr)
        {
            return;
        }
        if (!outcome)
        {
            fault(
                *run,
                control::step_status::data_error,
                {},
                std::format("an active tile didn't load: {}", outcome.error().message));
            return;
        }
        guarded(*run, [&] { advance_hosts(*run); });
    }

    // 1. The actors at t_k; 2. advance k to every host
    void step_executor::advance_hosts(run_state& run)
    {
        step_context& step = *run.step;
        enter_phase(run, protocol::world_phase::actors);
        step.actors = run.loaded.actors.at(step.request.simulation_time_ns);

        enter_phase(run, protocol::world_phase::advance);
        const std::uint64_t run_id = run.id;
        run.outputs->coordinator->advance(
            { .step_index = step.request.step_index,
              .simulation_time_ns = step.request.simulation_time_ns,
              .delta_time_ns = step.request.delta_time_ns },
            [this, run_id](phase_result result)
            {
                queue_->post([this, run_id, result = std::move(result)]() mutable
                             { after_advance(run_id, std::move(result)); });
            });
    }

    // 3. Validate, place, contacts, state k; 4. the samples; 5. observe k
    void step_executor::after_advance(const std::uint64_t run_id, phase_result result)
    {
        run_state* run = current_run(run_id);
        if (run == nullptr)
        {
            return;
        }
        if (result.status != control::step_status::ok)
        {
            fault(*run, result.status, std::move(result.host_id), std::move(result.message));
            return;
        }
        guarded(
            *run,
            [&]
            {
                step_context& step = *run->step;
                const control::step_request& request = step.request;
                step.advance_replies = result.advance_replies();

                enter_phase(*run, protocol::world_phase::compose);
                const std::shared_ptr<const composed_state> previous = states_.latest();
                composed_state state{ .step_index = request.step_index,
                                      .simulation_time_ns = request.simulation_time_ns,
                                      .actors = step.actors,
                                      .active_tiles = tiles_.active() };
                for (std::size_t i = 0; i < run->hosts.size(); ++i)
                {
                    const run_host& host = run->loaded.hosts[i];
                    const protocol::vehicle_state& report = step.advance_replies[i].vehicle_state;
                    const wh::report_expectation expected{
                        .step_index = request.step_index,
                        .simulation_time_ns = request.simulation_time_ns,
                        .delta_time_ns = request.delta_time_ns,
                        .previous =
                            request.step_index == 0 || !previous ? host.initial_state : previous->vehicles[i].state,
                    };
                    if (auto violation = wh::check_vehicle_report(report, expected))
                    {
                        fault(*run, control::step_status::host_fault, host.request.host_id, std::move(*violation));
                        return;
                    }
                    state.vehicles.push_back(
                        { .host_id = host.request.host_id,
                          .entity = host.vehicle,
                          .group = host.group,
                          .state = report });
                }

                enter_phase(*run, protocol::world_phase::contacts);
                if (run->outputs->contacts)
                {
                    auto contacts = run->outputs->contacts->check(state);
                    if (!contacts)
                    {
                        fault(
                            *run,
                            control::step_status::data_error,
                            {},
                            std::format("the contacts failed: {}", contacts.error().message));
                        return;
                    }
                    for (std::size_t i = 0; i < state.vehicles.size() && i < contacts->size(); ++i)
                    {
                        state.vehicles[i].contacts = std::move((*contacts)[i].contacts);
                        state.vehicles[i].on_drivable = (*contacts)[i].on_drivable;
                        state.vehicles[i].no_ground = (*contacts)[i].no_ground;
                    }
                }
                // State k: requests answer from it from now on (05 §3.1)
                step.state = std::make_shared<const composed_state>(std::move(state));
                states_.compose(step.state);

                enter_phase(*run, protocol::world_phase::sensors);
                if (run->outputs->sensors)
                {
                    auto produced = run->outputs->sensors->produce(*step.state);
                    if (!produced)
                    {
                        fault(*run, "the sensors failed", produced.error());
                        return;
                    }
                    step.sensors = std::move(*produced);
                }
                else
                {
                    // No sensor produces: every subscribed sensor's range is empty (its key's sequence stays 0)
                    step.sensors = {};
                    for (const run_state::host& host : run->hosts)
                    {
                        auto& ranges = step.sensors.ranges.emplace_back();
                        for (const run_sensor& sensor : host.sensors)
                        {
                            ranges.push_back({ .sensor_id = sensor.sensor_id });
                        }
                    }
                }
                step.sensors.ranges.resize(run->hosts.size());
                // Lockstep samples go out before observe k (05 §3)
                for (const produced_sample& sample : step.sensors.samples)
                {
                    run->outputs->samples->publish(sample.key, sample.frame.span());
                }

                enter_phase(*run, protocol::world_phase::observe);
                step.observes.clear();
                for (std::size_t i = 0; i < run->hosts.size(); ++i)
                {
                    const composed_vehicle& vehicle = step.state->vehicles[i];
                    step.observes.push_back(
                        { .step_index = request.step_index,
                          .simulation_time_ns = request.simulation_time_ns,
                          .sensor_ranges = step.sensors.ranges[i],
                          .contacts = vehicle.contacts,
                          .on_drivable = vehicle.on_drivable });
                }
                const std::uint64_t id = run->id;
                run->outputs->coordinator->observe(
                    step.observes,
                    [this, id](phase_result observed)
                    {
                        queue_->post([this, id, observed = std::move(observed)]() mutable
                                     { after_observe(id, std::move(observed)); });
                    });
            });
    }

    // 6. The World's scene stream; 7. the step_result
    void step_executor::after_observe(const std::uint64_t run_id, phase_result result)
    {
        run_state* run = current_run(run_id);
        if (run == nullptr)
        {
            return;
        }
        if (result.status != control::step_status::ok)
        {
            fault(*run, result.status, std::move(result.host_id), std::move(result.message));
            return;
        }
        guarded(
            *run,
            [&]
            {
                step_context& step = *run->step;
                const std::vector<wh::observe_reply> observed = result.observe_replies();

                enter_phase(*run, protocol::world_phase::publishing);
                const std::uint64_t world_first = run->outputs->publisher.next_sequence();
                step_requests requests = journal_.end_step();
                std::vector<protocol::timeline_event_entry> markers = std::move(step.sensors.events);
                markers.insert(markers.end(), requests.events.begin(), requests.events.end());
                auto frames = run->outputs->publisher.step_messages(step.state, markers, requests.objects);
                if (!frames)
                {
                    fault(*run, "the scene stream couldn't be framed", frames.error());
                    return;
                }
                for (const scene_frame& frame : *frames)
                {
                    publish_frame(*run->outputs->scene, frame);
                    const std::scoped_lock lock{ mutex_ };
                    ++stream_published_;
                    bytes_published_ += frame.frame.size();
                }

                const control::step_request& request = step.request;
                control::step_result reply{ .step_index = request.step_index,
                                            .status =
                                                completed_step_status(request.step_index, run->loaded.step_count) };
                reply.sources.push_back(
                    { .source = {},
                      .stream_first = world_first,
                      .stream_end = run->outputs->publisher.next_sequence() });
                for (std::size_t i = 0; i < run->hosts.size(); ++i)
                {
                    const std::string& host_id = run->loaded.hosts[i].request.host_id;
                    reply.sources.push_back(
                        { .source = host_id,
                          .stream_first = observed[i].stream_first,
                          .stream_end = observed[i].stream_end });
                }
                for (std::size_t i = 0; i < run->hosts.size(); ++i)
                {
                    for (const wh::sensor_range& range : step.sensors.ranges[i])
                    {
                        reply.sensor_ranges.push_back(
                            { .host_id = run->loaded.hosts[i].request.host_id,
                              .sensor_id = range.sensor_id,
                              .first = range.first,
                              .end = range.end });
                    }
                }
                step.close_phase(clock::now());
                reply.timings.push_back({ .process = {}, .phases = std::move(step.timings) });
                for (std::size_t i = 0; i < run->hosts.size(); ++i)
                {
                    control::process_timings host{ .process = run->loaded.hosts[i].request.host_id,
                                                   .phases = step.advance_replies[i].timings };
                    host.phases.insert(host.phases.end(), observed[i].timings.begin(), observed[i].timings.end());
                    reply.timings.push_back(std::move(host));
                }

                record_step(*run, step.sensors, *frames, reply);
                {
                    const std::scoped_lock lock{ mutex_ };
                    ++timings_.steps;
                    timings_.stream_messages += stream_published_;
                    timings_.stream_bytes += bytes_published_;
                    for (const control::process_timings& process : reply.timings)
                    {
                        for (const protocol::phase_timing& phase : process.phases)
                        {
                            timings_.phases[{ process.process, phase.name }] += phase.microseconds;
                        }
                    }
                }

                // The retry cache: this step is the last committed one now
                run->last = retry_cache{ .result = reply,
                                         .scene = std::move(*frames),
                                         .samples = std::move(step.sensors.samples),
                                         .observes = std::move(step.observes) };
                run->next_step = request.step_index + 1;
                run->committed = std::move(step.state);
                step_completion done = std::move(step.done);
                run->step.reset();
                finish_operation();
                if (done)
                {
                    done(std::move(reply));
                }
            });
    }

    // ---- resume (02a §3.5): the pending phase to the silent hosts, then the rest of the step

    void step_executor::start_resume(control::step_request request, step_completion done)
    {
        run_state* run = run_.get();
        const auto refuse = [&](std::string message)
        {
            finish_operation();
            log::get("world")->warn("step {}: {}", request.step_index, message);
            done(
                control::step_result{ .step_index = request.step_index,
                                      .status = control::step_status::world_fault,
                                      .fault = { .message = std::move(message) } });
        };
        if (run == nullptr || !run->step || !run->outputs)
        {
            refuse("there's no faulted step to resume");
            return;
        }
        if (run->step->request.step_index != request.step_index)
        {
            refuse(
                std::format("step {} isn't the faulted step, {}", request.step_index, run->step->request.step_index));
            return;
        }
        const auto pending = run->outputs->coordinator->pending();
        if (!pending)
        {
            refuse(std::format("step {} has no host phase to resume", request.step_index));
            return;
        }
        step_context& step = *run->step;
        step.done = std::move(done);
        guarded(*run, [&] { resume_phase(*run, pending->first == wh::host_phase::advance); });
    }

    void step_executor::resume_phase(run_state& run, const bool advancing)
    {
        step_context& step = *run.step;
        enter_phase(run, advancing ? protocol::world_phase::advance : protocol::world_phase::observe);
        if (!advancing)
        {
            // A host may be silent because a sample didn't reach it (02a §3.5)
            for (const produced_sample& sample : step.sensors.samples)
            {
                run.outputs->samples->publish(sample.key, sample.frame.span());
            }
        }
        const std::uint64_t run_id = run.id;
        run.outputs->coordinator->resume(
            [this, run_id, advancing](phase_result result)
            {
                queue_->post(
                    [this, run_id, advancing, result = std::move(result)]() mutable
                    {
                        if (advancing)
                        {
                            after_advance(run_id, std::move(result));
                        }
                        else
                        {
                            after_observe(run_id, std::move(result));
                        }
                    });
            });
    }

    // ---- replay (02 §7.2 rule 2): the cache again, with the original sequences

    void step_executor::start_replay(control::step_request request, step_completion done)
    {
        run_state* run = run_.get();
        if (run == nullptr || !run->last || run->last->result.step_index != request.step_index || !run->outputs)
        {
            finish_operation();
            done(
                control::step_result{
                    .step_index = request.step_index,
                    .status = control::step_status::world_fault,
                    .fault = { .message = std::format("step {} isn't the last committed step", request.step_index) } });
            return;
        }
        log::get("world")->info("step {}: re-publishing for a retry", request.step_index);
        run->step = std::make_unique<step_context>();
        run->step->request = request;
        run->step->done = std::move(done);
        run->step->replaying = true;
        guarded(
            *run,
            [&]
            {
                for (const produced_sample& sample : run->last->samples)
                {
                    run->outputs->samples->publish(sample.key, sample.frame.span());
                }
                {
                    const std::scoped_lock lock{ mutex_ };
                    phase_ = protocol::world_phase::observe;
                    phase_start_ = clock::now();
                }
                const std::uint64_t run_id = run->id;
                run->outputs->coordinator->observe(
                    run->last->observes,
                    [this, run_id](phase_result result)
                    {
                        queue_->post([this, run_id, result = std::move(result)]() mutable
                                     { after_replay_observe(run_id, std::move(result)); });
                    });
            });
    }

    void step_executor::after_replay_observe(const std::uint64_t run_id, phase_result result)
    {
        run_state* run = current_run(run_id);
        if (run == nullptr)
        {
            return;
        }
        if (result.status != control::step_status::ok)
        {
            log::get("world")->warn(
                "step {}: the hosts' re-publication failed: {}{}",
                run->step->request.step_index,
                result.host_id.empty() ? std::string{} : std::format("host {}: ", result.host_id),
                result.message);
        }
        {
            const std::scoped_lock lock{ mutex_ };
            phase_ = protocol::world_phase::publishing;
            phase_start_ = clock::now();
        }
        guarded(
            *run,
            [&]
            {
                for (const scene_frame& frame : run->last->scene)
                {
                    publish_frame(*run->outputs->scene, frame);
                    const std::scoped_lock lock{ mutex_ };
                    ++stream_published_;
                    bytes_published_ += frame.frame.size();
                }
                step_completion done = std::move(run->step->done);
                run->step.reset();
                finish_operation();
                if (done)
                {
                    done(run->last->result);
                }
            });
    }

    // ---- The requests' view, and captures (02a §9)

    void step_executor::publish_view(const run_state* const run)
    {
        if (run == nullptr)
        {
            view_.store(nullptr);
            journal_.reset(nullptr);
            return;
        }
        auto view = std::make_shared<run_view>(run_view{ .session_id = run->session_id,
                                                         .run = run->shared,
                                                         .vehicles = {},
                                                         .active_radius_m = run->active_radius_m });
        for (const run_state::host& host : run->hosts)
        {
            view->vehicles.push_back(host.vehicle);
        }
        if (const auto previous = view_.load(); !previous || previous->run != run->shared)
        {
            journal_.reset(run->shared.get());
        }
        view_.store(std::move(view));
    }

    void step_executor::capture(wh::capture_request request, capture_completion done)
    {
        queue_->post([this, request = std::move(request), done = std::move(done)]() mutable
                     { done(run_capture(request)); });
    }

    capture_outcome step_executor::run_capture(const wh::capture_request& request)
    {
        const auto failed = [](std::string message)
        {
            return capture_outcome{ .status = wh::request_status::failed,
                                    .diagnostics = { error_diagnostic(std::move(message)) } };
        };
        const run_state* run = run_.get();
        if (run == nullptr || !run->committed || !run->outputs)
        {
            return failed(run == nullptr ? "no run is loaded" : "no step is committed yet");
        }
        if (!run->outputs->captures)
        {
            return failed("the run has no sensors to capture with");
        }
        try
        {
            return run->outputs->captures->capture(request, *run->committed);
        }
        catch (const std::exception& e)
        {
            log::get("world")->error("the capture threw: {}", e.what());
            return failed(std::format("internal_error: {}", e.what()));
        }
    }

    // ---- unload (02 §5.7)

    void step_executor::unload()
    {
        (void)wait_first_active_set();
        const auto drop = [this]
        {
            std::unique_ptr<run_state> run;
            {
                const std::scoped_lock lock{ mutex_ };
                run = std::move(run_);
                publish_view(nullptr);
            }
            run.reset(); // its channels and sinks, outside the lock
            states_.clear();
        };
        if (queue_->on_queue_thread())
        {
            drop();
        }
        else
        {
            queue_->run(drop);
        }
    }

    run_timings step_executor::timings() const
    {
        const std::scoped_lock lock{ mutex_ };
        return run_ ? timings_ : run_timings{};
    }

    bool step_executor::hosts_ready() const
    {
        const std::scoped_lock lock{ mutex_ };
        return run_ != nullptr && run_->every_host_subscribed();
    }

    run_progress step_executor::progress() const
    {
        const std::scoped_lock lock{ mutex_ };
        run_progress progress{ .phase = phase_,
                               .stream_published = stream_published_,
                               .bytes_published = bytes_published_ };
        if (operating_)
        {
            progress.phase_elapsed_ms = static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - phase_start_).count());
            if (run_ && run_->outputs &&
                (phase_ == protocol::world_phase::advance || phase_ == protocol::world_phase::observe))
            {
                progress.waiting_for = run_->outputs->coordinator->waiting_for();
            }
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
                             .registration_closed = run_->registration_closed,
                             .next_step = run_->next_step };
        for (std::size_t i = 0; i < run_->hosts.size(); ++i)
        {
            const run_state::host& host = run_->hosts[i];
            const run_host& loaded = run_->loaded.hosts[i];
            summary.hosts.push_back(
                { .host_id = loaded.request.host_id,
                  .vehicle = loaded.vehicle,
                  .initial_state = loaded.initial_state,
                  .registered = host.vehicle != nullptr,
                  .subscribed = host.subscribed,
                  .contact_triangles = host.vehicle ? host.vehicle->contact_mesh.triangle_count() : 0,
                  .privileged = host.vehicle ? host.vehicle->privileged : wh::privileged_switches{},
                  .sensors = host.sensors });
        }
        return summary;
    }
} // namespace avis::world
