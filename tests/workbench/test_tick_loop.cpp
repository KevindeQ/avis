// The simulation thread's tick loop (docs/tasks/12-workbench.md §12.21): tick_controller's actions carried out
// through a scripted lockstep_run, with a made-up wall clock. The run answers each step after a latency of its own,
// and can fail a step or report timeline events.

#include "simulation/gui_sink.h"
#include "simulation/lockstep_run.h"
#include "simulation/simulation_command.h"
#include "simulation/simulation_thread.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/snapshot.h"
#include "avis/simulation/time.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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

        simulation::simulation_status last;
        // The run history as posted: starts, then the steps and the markers outside steps since the last start
        std::vector<simulation::history_start> starts;
        std::vector<simulation::history_step> steps;
        std::vector<simulation::history_marker> markers;
        std::vector<simulation::remote_log> logs;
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
                if (!plan_.load_ok)
                {
                    finished.failure = lockstep_failure::load_failed;
                    finished.message = "world-0 refused the load: gpu_unsupported";
                }
                events.emplace_back(std::move(finished));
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
            if (const auto found = plan_.events.find(result.step_index); found != plan_.events.end())
            {
                protocol::timeline_event event{ .step_index = result.step_index };
                for (const protocol::timeline_event_kind kind : found->second)
                {
                    event.events.push_back({ .kind = kind, .host_id = "host-a", .message = "scripted" });
                }
                messages.push_back({ .source = 0, .sequence = 0, .message = std::move(event) });
            }
            return messages;
        }

        simulation::sensor_observer* observer() noexcept override
        {
            return nullptr;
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

    private:
        const script& plan_;
        std::map<step_index, lockstep_failure> failures_left_ = plan_.failures;
        std::vector<simulation::remote_log> logs_left_ = plan_.logs;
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
