// The simulation thread's tick loop (docs/tasks/12-workbench.md §12.21): tick_controller's actions carried out
// through a scripted lockstep_run, with a made-up wall clock. The run answers each step after a latency of its own,
// and can fail a step or report timeline events. Also the run history (12.22) and the debug layers (12.23).

#include "simulation/gui_sink.h"
#include "simulation/lockstep_run.h"
#include "simulation/sensor_capture.h"
#include "simulation/simulation_command.h"
#include "simulation/simulation_thread.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/sensor.h"
#include "avis/scene/snapshot.h"
#include "avis/simulation/time.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace protocol = avis::network::protocol;
namespace scene = avis::scene;
namespace simulation = avis::workbench::simulation;
namespace world = avis::network::protocol::world;
using namespace std::chrono_literals;
using avis::simulation::marker_kind;
using avis::simulation::step_index;
using simulation::clock_state;
using simulation::lockstep_failure;
using simulation::simulation_loop;
using clock_type = simulation_loop::clock;

namespace
{
    const clock_type::time_point start_time = clock_type::time_point{ 1h };
    constexpr avis::simulation::simulation_duration delta_time = 100ms;

    avis::simulation::simulation_duration t(const step_index k)
    {
        return avis::simulation::time_of_step(k, delta_time);
    }

    class recording_sink final : public simulation::gui_sink
    {
    public:
        void tree_changed(std::vector<scene::tree_change>) override {}
        void selected_entity_changed(std::optional<scene::reflected_entity>) override {}
        void statistics_changed(
            const scene::scene_statistics&, const avis::workbench::representation::representation_statistics&) override
        {}
        void follow_target_changed(const simulation::follow_target&) override {}
        void stale_changed(std::vector<avis::workbench::representation::stale_change>) override {}

        void status_changed(const simulation::simulation_status& status) override
        {
            last = status;
        }

        void history_started(const simulation::history_start& start) override
        {
            starts.push_back(start);
            steps.clear();
            markers.clear();
        }

        void history_appended(simulation::history_step step) override
        {
            steps.push_back(std::move(step));
        }

        void history_marker_added(simulation::history_marker marker) override
        {
            markers.push_back(std::move(marker));
        }

        void logs_received(std::vector<simulation::remote_log> received) override
        {
            logs.insert(logs.end(), received.begin(), received.end());
        }

        void layers_started(std::vector<simulation::host_layers> enabled) override
        {
            layer_starts.push_back(std::move(enabled));
        }

        void layers_known(simulation::host_layers known) override
        {
            known_layers.push_back(std::move(known));
        }

        simulation::simulation_status last;
        // The run history as posted: starts, then the steps and the markers outside steps since the last start
        std::vector<simulation::history_start> starts;
        std::vector<simulation::history_step> steps;
        std::vector<simulation::history_marker> markers;
        std::vector<simulation::remote_log> logs;
        std::vector<std::vector<simulation::host_layers>> layer_starts;
        std::vector<simulation::host_layers> known_layers;
    };

    // What every run of a provider does
    struct script
    {
        std::uint64_t step_count = 100;
        bool load_ok = true;
        clock_type::duration load_latency = 5ms;
        clock_type::duration latency = 1ms; // from send to completion
        std::map<step_index, clock_type::duration> slow; // steps with a latency of their own
        std::map<step_index, lockstep_failure> failures; // the first send of the step fails
        std::map<step_index, std::vector<protocol::timeline_event_kind>> events;
        std::optional<avis::simulation::pause_set> pause_on;
        bool timings = false; // each result carries the World's and host-a's timings
        std::vector<std::vector<std::string>> plots; // visualization.plots
        std::vector<simulation::remote_log> logs; // given by the first take_logs
        // Debug layers: the scenario's (a run with them has host-a, index 0), what a `layers` reply knows, and the
        // entities host-a creates in a step (local id, layer)
        std::vector<simulation::host_layers> layers;
        std::vector<std::string> known_layers;
        std::map<step_index, std::vector<std::pair<std::uint64_t, std::string>>> created;
        // The World's world_tiles at step 0 (12.24), and the scenario's sun override
        std::optional<protocol::world_tiles> tiles;
        std::optional<world::sun_override> sun_override;
        // The capture's answer (12.28); without one a capture fails
        std::optional<simulation::capture_result> capture;
    };

    class fake_run final : public simulation::lockstep_run
    {
    public:
        explicit fake_run(const script& plan) : plan_{ plan } {}

        avis::simulation::simulation_duration delta_time() const override
        {
            return ::delta_time;
        }

        std::optional<avis::simulation::pause_set> pause_on() const override
        {
            return plan_.pause_on;
        }

        std::unordered_map<std::uint64_t, std::filesystem::path> mesh_files() const override
        {
            return {};
        }

        std::vector<std::vector<std::string>> plots() const override
        {
            return plan_.plots;
        }

        std::vector<simulation::remote_log> take_logs() override
        {
            return std::exchange(logs_left_, {});
        }

        std::optional<world::sun_override> sun_override() const override
        {
            return plan_.sun_override;
        }

        std::vector<simulation::host_layers> layers() const override
        {
            return layers_;
        }

        avis::result<void> set_layers(const std::string_view host, std::vector<std::string> enabled) override
        {
            const auto found = std::ranges::find(layers_, host, &simulation::host_layers::host);
            if (found == layers_.end())
            {
                return std::unexpected{ avis::error{ .message = "not a host of the run" } };
            }
            found->layers = enabled;
            layer_sends.push_back({ .host = std::string{ host }, .layers = std::move(enabled) });
            answers_.push_back({ .host = std::string{ host }, .ok = true, .known = plan_.known_layers });
            return {};
        }

        avis::result<void> load(const clock::time_point now) override
        {
            ++loads;
            flight_.reset();
            load_due_ = now + plan_.load_latency;
            return {};
        }

        avis::result<void> step(const world::step_request& request, const clock::time_point now) override
        {
            sent.emplace_back(request.step_index, now);
            const auto slow = plan_.slow.find(request.step_index);
            flight_ = { request.step_index, now + (slow != plan_.slow.end() ? slow->second : plan_.latency) };
            return {};
        }

        void unload(clock::time_point) override
        {
            ++unloads;
            flight_.reset();
            load_due_.reset();
        }

        std::vector<simulation::lockstep_event> update(const clock::time_point now) override
        {
            std::vector<simulation::lockstep_event> events;
            if (load_due_ && now >= *load_due_)
            {
                load_due_.reset();
                simulation::load_finished finished{ .ok = plan_.load_ok, .step_count = plan_.step_count };
                if (!plan_.layers.empty())
                {
                    finished.world = world::load_reply{ .hosts = { { .host_id = "host-a" } } };
                }
                if (!plan_.load_ok)
                {
                    finished.failure = lockstep_failure::load_failed;
                    finished.message = "world-0 refused the load: gpu_unsupported";
                }
                events.emplace_back(std::move(finished));
            }
            for (simulation::layers_answered& answer : std::exchange(answers_, {}))
            {
                events.emplace_back(std::move(answer));
            }
            if (flight_ && now >= flight_->second)
            {
                const step_index k = flight_->first;
                flight_.reset();
                if (const auto failure = failures_left_.find(k); failure != failures_left_.end())
                {
                    events.emplace_back(
                        simulation::step_failed{
                            .step = k, .failure = failure->second, .process = "host-a", .message = "scripted" });
                    failures_left_.erase(failure);
                }
                else
                {
                    world::step_result result{ .step_index = k,
                                               .status = k + 1 == plan_.step_count ? world::step_status::end_of_data :
                                                                                     world::step_status::ok };
                    if (plan_.timings)
                    {
                        result.timings = { { .process = "", .phases = { { "advance_wait", 1500 } } },
                                           { .process = "host-a", .phases = { { "advance", 700 + k } } } };
                    }
                    events.emplace_back(simulation::step_completed{ .result = std::move(result) });
                }
            }
            return events;
        }

        std::optional<clock::time_point> next_due() const override
        {
            std::optional<clock::time_point> due = load_due_;
            if (flight_ && (!due || flight_->second < *due))
            {
                due = flight_->second;
            }
            return due;
        }

        std::vector<simulation::process_state> statuses(clock::time_point) const override
        {
            return { { .id = "world-0" }, { .id = "host-a" } };
        }

        std::string long_step_text(clock::time_point) const override
        {
            return {};
        }

        avis::result<std::vector<simulation::stream_message>> take(const world::step_result& result) override
        {
            std::vector<simulation::stream_message> messages;
            if (plan_.tiles && result.step_index == 0)
            {
                messages.push_back({ .source = 0, .sequence = 0, .message = *plan_.tiles });
            }
            if (const auto found = plan_.events.find(result.step_index); found != plan_.events.end())
            {
                protocol::timeline_event event{ .step_index = result.step_index };
                for (const protocol::timeline_event_kind kind : found->second)
                {
                    event.events.push_back({ .kind = kind, .host_id = "host-a", .message = "scripted" });
                }
                messages.push_back({ .source = 0, .sequence = 0, .message = std::move(event) });
            }
            if (const auto found = plan_.created.find(result.step_index); found != plan_.created.end())
            {
                protocol::entity_update update{ .step_index = result.step_index };
                for (const auto& [local, layer] : found->second)
                {
                    update.operations.push_back(
                        { .entity = protocol::make_entity_id(protocol::entity_source::host, 0, local),
                          .name = layer,
                          .category = protocol::entity_category::geometry,
                          .layer = layer });
                }
                messages.push_back({ .source = 1, .sequence = 0, .message = std::move(update) });
            }
            return messages;
        }

        simulation::sensor_observer* observer() noexcept override
        {
            return nullptr;
        }

        avis::any_sender_of<simulation::capture_result>
            capture(const protocol::world_host::capture_request& request) override
        {
            capture_requests.push_back(request);
            if (!plan_.capture)
            {
                return stdexec::just_error(avis::error{ .message = "scripted: no capture" });
            }
            return stdexec::just(*plan_.capture);
        }

        // The wall time between consecutive sends of steps first..last
        std::vector<clock::duration> intervals(const step_index first, const step_index last) const
        {
            std::vector<clock::duration> found;
            for (std::size_t i = 1; i < sent.size(); ++i)
            {
                if (sent[i - 1].first >= first && sent[i].first <= last && sent[i].first == sent[i - 1].first + 1)
                {
                    found.push_back(sent[i].second - sent[i - 1].second);
                }
            }
            return found;
        }

        std::size_t sends_of(const step_index k) const
        {
            return static_cast<std::size_t>(
                std::ranges::count(sent, k, &std::pair<step_index, clock::time_point>::first));
        }

        std::vector<std::pair<step_index, clock::time_point>> sent;
        int loads = 0;
        int unloads = 0;
        std::vector<simulation::host_layers> layer_sends; // the `layers` requests
        std::vector<protocol::world_host::capture_request> capture_requests;

    private:
        const script& plan_;
        std::map<step_index, lockstep_failure> failures_left_ = plan_.failures;
        std::vector<simulation::remote_log> logs_left_ = plan_.logs;
        std::vector<simulation::host_layers> layers_ = plan_.layers;
        std::vector<simulation::layers_answered> answers_; // given by the next update
        std::optional<clock::time_point> load_due_;
        std::optional<std::pair<step_index, clock::time_point>> flight_;
    };

    class fake_provider final : public simulation::run_provider
    {
    public:
        avis::result<std::unique_ptr<simulation::lockstep_run>> prepare(std::function<void()>) override
        {
            auto run = std::make_unique<fake_run>(plan);
            runs.push_back(run.get());
            return run;
        }

        script plan;
        std::vector<fake_run*> runs; // owned by the loop; the last one lives
    };

    struct loop_fixture
    {
        explicit loop_fixture(avis::simulation::pause_set pauses = {}, const bool with_provider = true)
        {
            simulation::simulation_settings settings;
            settings.pause_on = std::move(pauses);
            settings.runs = with_provider ? &provider : nullptr;
            loop.emplace(assets, snapshots, sink, settings, now);
        }

        void handle(const simulation::simulation_command& command)
        {
            loop->handle(command, now);
        }

        // Runs every wake-up the loop asks for up to `target`, then the one at `target`
        void run_until(const clock_type::time_point target)
        {
            for (int guard = 0; guard < 100'000; ++guard)
            {
                const clock_type::time_point due = loop->next_due();
                if (due > target)
                {
                    break;
                }
                now = std::max(now, due);
                loop->update(now);
                if (loop->next_due() <= now)
                {
                    now += 1us; // something due at once: move on a little
                }
            }
            now = target;
            loop->update(now);
        }

        void run_for(const clock_type::duration duration)
        {
            run_until(now + duration);
        }

        fake_run& run() const
        {
            return *provider.runs.back();
        }

        const simulation::simulation_status& status() const
        {
            return sink.last;
        }

        // The newest snapshot's step and anchor
        std::pair<step_index, avis::simulation::time_anchor> shown()
        {
            const scene::snapshot_reference reference = snapshots.acquire();
            return { reference->step, reference->anchor };
        }

        void start()
        {
            handle(simulation::start_simulation{});
            run_for(10ms); // the load, step 0
            REQUIRE(status().state == clock_state::running);
        }

        clock_type::time_point now = start_time;
        scene::asset_cache assets;
        scene::snapshot_buffer snapshots;
        recording_sink sink;
        fake_provider provider;
        std::optional<simulation_loop> loop;
    };
} // namespace

TEST_CASE(
    "tick loop: at 1x a fast World commits every Δt; a slow one clamps T without a burst after", "[workbench][unit]")
{
    loop_fixture fixture;
    fixture.provider.plan.slow = { { 10, 300ms }, { 11, 300ms }, { 12, 300ms } };
    fixture.start();
    CHECK(fixture.status().local == false);
    CHECK(fixture.status().step_count == 100u);
    CHECK(fixture.status().processes.size() == 2);

    fixture.run_for(950ms);
    // Steps 1 to 9 at Δt
    for (const auto interval : fixture.run().intervals(2, 9))
    {
        CHECK(interval == 100ms);
    }
    CHECK(fixture.status().effective_speed == Catch::Approx(1.0).margin(0.02));
    CHECK(fixture.status().step == 9u);
    CHECK(fixture.shown().first == 9u);
    CHECK(avis::simulation::simulation_clock::now().time_since_epoch() == t(9)); // the virtual clock, on this thread

    // Three slow steps: each next one goes as soon as the slow one commits, and the speed drops (an average over
    // about 8 commits: two at a third of the speed)
    fixture.run_for(700ms);
    CHECK(fixture.status().step == 11u);
    CHECK(fixture.status().effective_speed < 0.9);
    fixture.run_for(300ms);
    const auto slow = fixture.run().intervals(10, 13);
    REQUIRE(slow.size() == 3);
    for (const auto interval : slow)
    {
        CHECK(interval == 300ms);
    }

    // After them, no burst: T was clamped, so the steps go at Δt again
    fixture.run_for(2s);
    const auto after = fixture.run().intervals(13, 30);
    REQUIRE(after.size() > 10);
    for (const auto interval : after)
    {
        CHECK(interval >= 99ms);
    }
    CHECK(fixture.status().effective_speed == Catch::Approx(1.0).margin(0.05));
}

TEST_CASE("tick loop: pause, resume, single step and max", "[workbench][unit]")
{
    loop_fixture fixture;
    fixture.start();
    fixture.run_for(450ms); // step 4 committed at +400 ms
    REQUIRE(fixture.status().step == 4u);

    // Pause snaps the anchor to t_4
    fixture.handle(simulation::pause_simulation{});
    CHECK(fixture.status().state == clock_state::paused);
    auto [step, anchor] = fixture.shown();
    CHECK(step == 4u);
    CHECK(anchor.t_base == t(4));
    CHECK(anchor.rate == 0.0);
    const std::size_t sent = fixture.run().sent.size();
    fixture.run_for(2s);
    CHECK(fixture.run().sent.size() == sent);

    SECTION("resume holds the anchor until the next commit")
    {
        fixture.handle(simulation::resume_simulation{});
        CHECK(fixture.shown().second.rate == 0.0);
        fixture.run_for(60ms); // step 5 is due 50 ms after the resume (T was at t_4 + 50 ms)
        CHECK(fixture.status().step == 5u);
        CHECK(fixture.shown().second.t_base == t(4));
        CHECK(fixture.shown().second.rate > 0.0);
    }

    SECTION("a single step shows t_k at once")
    {
        fixture.handle(simulation::single_step{});
        fixture.run_for(5ms);
        std::tie(step, anchor) = fixture.shown();
        CHECK(step == 5u);
        CHECK(anchor.t_base == t(5));
        CHECK(anchor.rate == 0.0);
        CHECK(fixture.status().state == clock_state::paused);
    }

    SECTION("at max, the next step goes when the last commits")
    {
        fixture.handle(simulation::set_speed{ .maximum = true });
        fixture.handle(simulation::resume_simulation{});
        fixture.run_for(100ms);
        const auto intervals = fixture.run().intervals(6, 50);
        REQUIRE(intervals.size() > 20);
        for (const auto interval : intervals)
        {
            CHECK(interval <= 2ms);
        }
    }
}

TEST_CASE(
    "tick loop: a matching marker pauses with its step on screen, at the same step every run", "[workbench][unit]")
{
    auto pauses = avis::simulation::pause_set{}.add(marker_kind::contact_start);
    loop_fixture fixture{ pauses };
    fixture.provider.plan.events = { { 3, { protocol::timeline_event_kind::warning } },
                                     { 7, { protocol::timeline_event_kind::contact_start } } };

    for (int run = 0; run < 2; ++run)
    {
        CAPTURE(run);
        fixture.start();
        fixture.run_for(3s);
        CHECK(fixture.status().state == clock_state::paused);
        CHECK(fixture.status().step == 7u);
        CHECK(fixture.status().paused_by == "contact_start at step 7: scripted");
        const auto [step, anchor] = fixture.shown();
        CHECK(step == 7u);
        CHECK(anchor.t_base == t(7));
        CHECK(anchor.rate == 0.0);
        REQUIRE(fixture.loop->markers().size() == 2); // the warning didn't pause
        CHECK(fixture.loop->markers()[1].kind == marker_kind::contact_start);
        CHECK(fixture.loop->markers()[1].step == 7u);

        fixture.handle(simulation::stop_simulation{});
        CHECK(fixture.status().state == clock_state::stopped);
        CHECK(fixture.run().unloads == 1);
    }
    CHECK(fixture.provider.runs.size() == 2);

    SECTION("the scenario's pause_on replaces the configured list")
    {
        fixture.provider.plan.pause_on = avis::simulation::pause_set{}.add(marker_kind::warning);
        fixture.start();
        fixture.run_for(3s);
        CHECK(fixture.status().step == 3u);
    }
}

TEST_CASE("tick loop: failures pause with the banner's state and actions", "[workbench][unit]")
{
    loop_fixture fixture;

    SECTION("a failure: Retry Step sends the step again and the run goes on")
    {
        fixture.provider.plan.failures = { { 5, lockstep_failure::world_silent } };
        fixture.start();
        fixture.run_for(1s);
        CHECK(fixture.status().state == clock_state::paused);
        CHECK(fixture.status().step == 4u);
        REQUIRE(fixture.status().failure);
        const simulation::run_failure& failure = *fixture.status().failure;
        CHECK(failure.failure == lockstep_failure::world_silent);
        CHECK(failure.process == "host-a");
        CHECK(failure.step == 5u);
        CHECK(failure.can_retry);
        CHECK(failure.can_reload);
        CHECK(failure.can_stop);
        CHECK(simulation::describe(failure) == "host-a: world_silent at step 5: scripted");

        fixture.handle(simulation::retry_step{});
        CHECK_FALSE(fixture.status().failure);
        fixture.run_for(500ms);
        CHECK(fixture.run().sends_of(5) == 2);
        CHECK(fixture.status().state == clock_state::running);
        CHECK(fixture.status().step > 5u);
    }

    SECTION("a host fault: no retry or resume, a host_fault marker, and Reload Run starts again")
    {
        fixture.provider.plan.failures = { { 5, lockstep_failure::host_fault } };
        fixture.start();
        fixture.run_for(1s);
        REQUIRE(fixture.status().failure);
        CHECK(fixture.status().failure->failure == lockstep_failure::host_fault);
        CHECK_FALSE(fixture.status().failure->can_retry);
        CHECK(fixture.status().failure->can_reload);
        REQUIRE(fixture.loop->markers().size() == 1);
        CHECK(fixture.loop->markers()[0].kind == marker_kind::host_fault);
        CHECK(fixture.loop->markers()[0].step == 5u);

        fixture.handle(simulation::resume_simulation{});
        fixture.handle(simulation::retry_step{});
        fixture.run_for(1s);
        CHECK(fixture.status().state == clock_state::paused);
        CHECK(fixture.run().sends_of(5) == 1);

        fixture.handle(simulation::reload_run{});
        CHECK_FALSE(fixture.status().failure);
        fixture.run_for(10ms);
        CHECK(fixture.provider.runs.size() == 1); // the same run, loaded again
        CHECK(fixture.run().loads == 2);
        CHECK(fixture.run().unloads == 0);
        CHECK(fixture.status().state == clock_state::running);
        CHECK(fixture.status().step == 0u);
        CHECK(fixture.loop->markers().empty());
    }

    SECTION("a refused load stops the clock with the World's reason")
    {
        fixture.provider.plan.load_ok = false;
        fixture.handle(simulation::start_simulation{});
        fixture.run_for(10ms);
        CHECK(fixture.status().state == clock_state::stopped);
        REQUIRE(fixture.status().failure);
        CHECK(fixture.status().failure->failure == lockstep_failure::load_failed);
        CHECK(fixture.status().failure->message.contains("gpu_unsupported"));
        CHECK_FALSE(fixture.status().failure->can_retry);
        CHECK_FALSE(fixture.status().failure->can_stop);
        CHECK(fixture.status().failure->can_reload);
        CHECK(fixture.run().unloads == 1);
    }

    SECTION("Stop hides the banner")
    {
        fixture.provider.plan.failures = { { 2, lockstep_failure::stream_incomplete } };
        fixture.start();
        fixture.run_for(1s);
        REQUIRE(fixture.status().failure);
        fixture.handle(simulation::stop_simulation{});
        CHECK_FALSE(fixture.status().failure);
        CHECK(fixture.status().state == clock_state::stopped);
    }
}

TEST_CASE("tick loop: Start without a run source is refused, on the banner", "[workbench][unit]")
{
    loop_fixture fixture{ {}, false };
    fixture.handle(simulation::start_simulation{});
    CHECK(fixture.status().state == clock_state::stopped);
    CHECK(fixture.status().local);
    REQUIRE(fixture.status().failure);
    CHECK_FALSE(fixture.status().failure->failure);
    CHECK(fixture.status().failure->message.contains("open a run"));
}

TEST_CASE("tick loop: each committed step goes to the run history with its timings and markers", "[workbench][unit]")
{
    loop_fixture fixture;
    fixture.provider.plan.timings = true;
    fixture.provider.plan.plots = { { "host-a/control.steering" } };
    fixture.provider.plan.events = { { 3, { protocol::timeline_event_kind::contact_start } } };
    fixture.provider.plan.slow = { { 5, 2500ms } }; // over the default long_step_notice of 2 s
    fixture.provider.plan.failures = { { 8, lockstep_failure::host_fault } };
    fixture.provider.plan.logs = { { .source = "host-a", .record = { .message = "hello", .step_index = 2 } } };
    fixture.start();

    // The start, with the timestep and the scenario's plots
    REQUIRE(fixture.sink.starts.size() == 1);
    CHECK(fixture.sink.starts[0].delta_time == delta_time);
    CHECK(fixture.sink.starts[0].plots == std::vector<std::vector<std::string>>{ { "host-a/control.steering" } });

    fixture.run_for(5s);
    REQUIRE(fixture.status().state == clock_state::paused); // the fault at step 8
    REQUIRE(fixture.sink.steps.size() == 8); // steps 0–7

    // A step each, in order, with the timings as signals in milliseconds
    for (std::size_t k = 0; k < fixture.sink.steps.size(); ++k)
    {
        const simulation::history_step& step = fixture.sink.steps[k];
        CHECK(step.step == k);
        REQUIRE(step.samples.size() == 2);
        CHECK(step.samples[0].signal == "timing.world.advance_wait");
        CHECK(step.samples[0].value == Catch::Approx(1.5));
        CHECK(step.samples[0].unit == "ms");
        CHECK(step.samples[1].signal == "timing.host-a.advance");
        CHECK(step.samples[1].value == Catch::Approx((700.0 + static_cast<double>(k)) / 1000.0));
    }

    // The timeline event with its source, and the long step as the Workbench's own
    REQUIRE(fixture.sink.steps[3].markers.size() == 1);
    CHECK(fixture.sink.steps[3].markers[0].marker.kind == marker_kind::contact_start);
    CHECK(fixture.sink.steps[3].markers[0].source == "world");
    REQUIRE(fixture.sink.steps[5].markers.size() == 1);
    CHECK(fixture.sink.steps[5].markers[0].marker.kind == marker_kind::long_step);
    CHECK(fixture.sink.steps[5].markers[0].source == "workbench");
    CHECK(fixture.sink.steps[5].markers[0].marker.message == "step 5 took 2.5 s");
    CHECK(fixture.sink.steps[4].markers.empty());

    // The fault's marker comes outside a step
    REQUIRE(fixture.sink.markers.size() == 1);
    CHECK(fixture.sink.markers[0].marker.kind == marker_kind::host_fault);
    CHECK(fixture.sink.markers[0].marker.step == 8);
    CHECK(fixture.sink.markers[0].source == "host-a");

    // The logs as they came
    REQUIRE(fixture.sink.logs.size() == 1);
    CHECK(fixture.sink.logs[0].source == "host-a");
    CHECK(fixture.sink.logs[0].record.step_index == 2);

    // Reload: a new history
    fixture.handle(simulation::reload_run{});
    fixture.run_for(10ms);
    CHECK(fixture.sink.starts.size() == 2);
    CHECK(fixture.sink.markers.empty());
    CHECK(fixture.sink.steps.size() <= 1);
}

TEST_CASE("tick loop: a long step pauses when long_step is in the pause set", "[workbench][unit]")
{
    avis::simulation::pause_set pauses;
    pauses.add(marker_kind::long_step);
    loop_fixture fixture{ pauses };
    fixture.provider.plan.slow = { { 4, 2100ms } };
    fixture.start();
    fixture.run_for(4s);
    CHECK(fixture.status().state == clock_state::paused);
    CHECK(fixture.status().step == 4);
    CHECK(fixture.status().paused_by.starts_with("long_step at step 4"));
}

TEST_CASE(
    "tick loop: debug layers start as the scenario's, become known, and hide and send at once", "[workbench][unit]")
{
    loop_fixture fixture;
    fixture.provider.plan.layers = { { .host = "host-a", .layers = { "planner/corridor" } } };
    fixture.provider.plan.known_layers = { "planner/corridor", "planner/candidates", "perception/clusters" };
    fixture.provider.plan.created = { { 1, { { 1, "planner/corridor" }, { 2, "planner/lookahead" } } } };
    fixture.start();

    // The start state goes to the GUI
    REQUIRE(fixture.sink.layer_starts.size() == 1);
    CHECK(fixture.sink.layer_starts[0] == fixture.provider.plan.layers);

    // After step 0 each host is asked, with the layers it has on; its reply's new layers go to the GUI
    REQUIRE(!fixture.run().layer_sends.empty());
    CHECK(
        fixture.run().layer_sends[0] == simulation::host_layers{ .host = "host-a", .layers = { "planner/corridor" } });
    fixture.run_for(150ms); // step 1 commits
    REQUIRE(fixture.sink.known_layers.size() == 2);
    // A layer new in the stream (step 1), and the reply's, without the ones the GUI knows
    std::set<std::string> known;
    for (const simulation::host_layers& layers : fixture.sink.known_layers)
    {
        CHECK(layers.host == "host-a");
        for (const std::string& layer : layers.layers)
        {
            CHECK(known.insert(layer).second);
        }
    }
    CHECK(known == std::set<std::string>{ "planner/candidates", "perception/clusters", "planner/lookahead" });

    // Turning planner/corridor off hides its entity at once and sends the rest; the other entity stays
    const protocol::entity_id corridor = protocol::make_entity_id(protocol::entity_source::host, 0, 1);
    const protocol::entity_id lookahead = protocol::make_entity_id(protocol::entity_source::host, 0, 2);
    const auto visible = [&](const protocol::entity_id id)
    {
        const std::optional<scene::entity> found = fixture.loop->scene().find(id);
        REQUIRE(found);
        const auto* shown = fixture.loop->scene().registry().try_get<scene::components::visibility>(*found);
        return shown == nullptr || shown->visible;
    };
    CHECK(visible(corridor));
    const std::size_t sends = fixture.run().layer_sends.size();
    fixture.handle(simulation::pause_simulation{});
    fixture.run_for(1ms);
    CHECK(fixture.run().layer_sends.size() == sends + 1); // asked again at the pause
    fixture.handle(
        simulation::set_debug_layers{
            .host = "host-a", .enabled = { "planner/lookahead" }, .hidden = { "planner/corridor" } });
    fixture.run_for(simulation_loop::republish_interval);
    CHECK_FALSE(visible(corridor));
    CHECK(visible(lookahead));
    CHECK(
        fixture.run().layer_sends.back() ==
        simulation::host_layers{ .host = "host-a", .layers = { "planner/lookahead" } });
    CHECK(fixture.loop->presentation().hidden_layers.at("host-a").contains("planner/corridor"));

    // On again: shown; a reload starts from the layers turned on since, none hidden
    fixture.handle(
        simulation::set_debug_layers{ .host = "host-a", .enabled = { "planner/corridor", "planner/lookahead" } });
    fixture.run_for(simulation_loop::republish_interval);
    CHECK(visible(corridor));
    fixture.handle(simulation::reload_run{});
    fixture.run_for(10ms);
    REQUIRE(fixture.sink.layer_starts.size() == 2);
    CHECK(
        fixture.sink.layer_starts[1] ==
        std::vector<simulation::host_layers>{
            { .host = "host-a", .layers = { "planner/corridor", "planner/lookahead" } } });
    CHECK(fixture.loop->presentation().hidden_layers.empty());

    // A host that isn't the run's is only hidden locally
    fixture.handle(simulation::set_debug_layers{ .host = "host-z", .hidden = { "x" } });
    CHECK(fixture.run().layer_sends.back().host == "host-a");
}

TEST_CASE(
    "tick loop: the run's sun comes from world_tiles unless the scenario overrides it; tiles outlast a stop",
    "[workbench][unit]")
{
    loop_fixture fixture;
    protocol::world_tiles tiles{ .step_index = 0 };
    tiles.anchors.push_back({ .anchor_cell = 16 });
    tiles.tiles.push_back(
        { .tile_id = 0xabc,
          .anchor_cell = 16,
          .lods = { { .lod = 20, .hash = 77 } },
          .bounds_min = { -10.0f, -10.0f, 0.0f },
          .bounds_max = { 10.0f, 10.0f, 1.0f } });
    tiles.sun.direction = { 0.0f, 0.6f, 0.8f };
    fixture.provider.plan.tiles = tiles;
    const auto tile_count = [&]
    { return fixture.loop->scene().registry().view<scene::components::world_tile>().size(); };

    SECTION("the world's sun; the tiles stay while stopped")
    {
        fixture.start();
        CHECK(tile_count() == 1);
        CHECK(fixture.loop->scene().environment().sun_direction.isApprox(Eigen::Vector3f{ 0.0f, -0.6f, -0.8f }));
        CHECK(fixture.loop->presentation().environment.sun_direction.isApprox(Eigen::Vector3f{ 0.0f, -0.6f, -0.8f }));

        fixture.handle(simulation::stop_simulation{});
        fixture.run_for(10ms);
        CHECK(fixture.status().state == clock_state::stopped);
        CHECK(tile_count() == 1); // for spawn picking (12 §6.1)

        // A scenario's visualization keeps the run's sun
        fixture.handle(simulation::set_visualization{ .environment = { .sky_turbidity = 4.0f } });
        CHECK(fixture.loop->scene().environment().sun_direction.isApprox(Eigen::Vector3f{ 0.0f, -0.6f, -0.8f }));
        CHECK(fixture.loop->scene().environment().sky_turbidity == 4.0f);
    }

    SECTION("the scenario's override, as the World computes it")
    {
        fixture.provider.plan.sun_override = world::sun_override{ .azimuth = std::numbers::pi_v<float> / 2.0f,
                                                                  .elevation = std::numbers::pi_v<float> / 6.0f,
                                                                  .illuminance = 50'000.0f };
        fixture.start();
        // East, 30° up; the light travels away from it
        CHECK(fixture.loop->scene().environment().sun_direction.isApprox(
            Eigen::Vector3f{ -std::sqrt(3.0f) / 2.0f, 0.0f, -0.5f }, 1e-5f));
        CHECK(fixture.loop->scene().environment().sun_illuminance == 50'000.0f);
    }
}

TEST_CASE("tick loop: a capture and the sensor check become the Workbench's helpers", "[workbench][unit]")
{
    loop_fixture fixture;
    namespace wh = protocol::world_host;
    const auto points = [](const std::uint32_t count)
    {
        wh::lidar_points made{ .encoding = wh::lidar_encoding::float32, .point_count = count };
        made.positions.assign(count, Eigen::Vector3f{ 1.0f, 0.0f, 0.0f });
        return made;
    };
    simulation::capture_result answer{ .reply = { .status = wh::request_status::ok, .capture_id = "capture-1" } };
    answer.sample = points(3);
    answer.recorded = points(2);
    fixture.provider.plan.capture = answer;
    scene::scene& scene = fixture.loop->scene();
    const auto helper = [&](const std::string_view name) -> const scene::components::belief_geometry*
    {
        for (const auto [entity, id] : scene.registry().view<const scene::components::identity>().each())
        {
            if (id.name == name)
            {
                return scene.registry().try_get<scene::components::belief_geometry>(entity);
            }
        }
        return nullptr;
    };

    // Nothing to capture from before a run
    fixture.handle(simulation::capture_lidar{ .model = "vlp16" });
    CHECK(helper(simulation::capture_helper_name) == nullptr);

    fixture.start();
    fixture.handle(simulation::capture_lidar{ .model = "vlp16", .pose = { .position = { 1.0, 2.0, 3.0 } } });
    fixture.run_for(1ms);
    REQUIRE(fixture.run().capture_requests.size() == 1);
    CHECK(fixture.run().capture_requests[0].model == "vlp16");
    CHECK(fixture.run().capture_requests[0].world_pose.position == Eigen::Vector3d{ 1.0, 2.0, 3.0 });
    CHECK_FALSE(fixture.run().capture_requests[0].recorded_frame);
    const auto* captured = helper(simulation::capture_helper_name);
    REQUIRE(captured != nullptr);
    CHECK(captured->chunks().size() == 2); // the answer had a recorded frame anyway

    // The check follows the host's lidar, every committed step, with the recorded frame
    const auto lidar = scene.create_entity(
        { .name = "host-a top_lidar",
          .category = scene::entity_category::sensor,
          .local = { .position = { 5.0f, 0.0f, 1.5f } } });
    REQUIRE(lidar);
    scene.registry().emplace<scene::components::sensor>(*lidar, scene::components::sensor_kind::lidar);
    scene.update_world_transforms(); // as after a step
    fixture.handle(
        simulation::set_sensor_check{
            .host = "host-a", .sensor = "top_lidar", .model = "vlp16", .parameters = "range: 50" });
    fixture.run_for(1ms);
    REQUIRE(fixture.run().capture_requests.size() == 2);
    const wh::capture_request& check = fixture.run().capture_requests[1];
    CHECK(check.recorded_frame);
    CHECK(check.parameters == "range: 50");
    CHECK(check.world_pose.position.isApprox(Eigen::Vector3d{ 5.0, 0.0, 1.5 }));
    const auto* checked = helper(simulation::sensor_check_helper_name);
    REQUIRE(checked != nullptr);
    REQUIRE(checked->chunks().size() == 2);
    CHECK(checked->chunks()[0].colors.front() == simulation::synthetic_points_color);
    CHECK(checked->chunks()[1].colors.front() == simulation::recorded_points_color);

    fixture.run_for(250ms); // more steps, more checks
    CHECK(fixture.run().capture_requests.size() > 3);

    // Off: the check's helper goes, the capture's stays until the next run
    fixture.handle(simulation::set_sensor_check{});
    const std::size_t asked = fixture.run().capture_requests.size();
    fixture.run_for(250ms);
    CHECK(fixture.run().capture_requests.size() == asked);
    CHECK(helper(simulation::sensor_check_helper_name) == nullptr);
    CHECK(helper(simulation::capture_helper_name) != nullptr);
}
