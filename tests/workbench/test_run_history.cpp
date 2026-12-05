// The run history (docs/tasks/12-workbench.md §12.22): signals per step and their decimation at the limit, markers in
// step order, the signal names of 12 §11.3, and the World's and hosts' log records (remote_logs).

#include "simulation/remote_logs.h"
#include "simulation/run_history.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/diagnostics.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace protocol = avis::network::protocol;
namespace simulation = avis::workbench::simulation;
using avis::simulation::marker_kind;
using avis::simulation::step_index;

namespace
{
    simulation::history_marker marker(const marker_kind kind, const step_index step, std::string message = {})
    {
        return { .marker = { .kind = kind, .message = std::move(message), .step = step }, .source = "host-a" };
    }

    std::vector<std::byte> frame_of(const protocol::log_record& record)
    {
        auto encoded = avis::network::encode_message(0, record);
        REQUIRE(encoded);
        const auto bytes = encoded->span();
        return { bytes.begin(), bytes.end() };
    }
} // namespace

TEST_CASE("run history: signals are recorded per step and looked up by name and by property", "[workbench][unit]")
{
    simulation::run_history history;
    history.clear(std::chrono::milliseconds{ 20 });
    CHECK_FALSE(history.last_step());

    for (step_index k = 0; k < 5; ++k)
    {
        simulation::history_step step{ .step = k };
        step.samples.push_back(
            { .signal = "host-a/control.steering",
              .value = 0.1 * static_cast<double>(k),
              .unit = "rad",
              .entity = 42,
              .key = "control.steering" });
        if (k % 2 == 0)
        {
            step.samples.push_back({ .signal = "timing.world.compose", .value = 2.0, .unit = "ms" });
        }
        history.append(step);
    }

    CHECK(history.last_step() == 4u);
    REQUIRE(history.signals().size() == 2);
    const simulation::run_history::signal* steering = history.find("host-a/control.steering");
    REQUIRE(steering != nullptr);
    CHECK(steering->unit == "rad");
    CHECK(steering->steps == std::vector<step_index>{ 0, 1, 2, 3, 4 });
    CHECK(steering->values.back() == 0.4);
    CHECK(history.find_property(42, "control.steering") == steering);
    CHECK(history.find_property(42, "control.throttle") == nullptr);

    // A step without a value shows the one before; before the first there's none
    const simulation::run_history::signal* compose = history.find("timing.world.compose");
    REQUIRE(compose != nullptr);
    CHECK(history.value_at(*compose, 3) == std::pair<step_index, double>{ 2, 2.0 });
    CHECK(history.value_at(*steering, 2)->second == 0.2);

    // A step given again replaces its value
    history.append({ .step = 4, .samples = { { .signal = "host-a/control.steering", .value = -1.0 } } });
    CHECK(steering->values.size() == 5);
    CHECK(steering->values.back() == -1.0);

    // A new run starts empty
    history.clear();
    CHECK(history.signals().empty());
    CHECK_FALSE(history.last_step());
    CHECK(history.find("host-a/control.steering") == nullptr);
}

TEST_CASE("run history: at the limit the oldest half of a signal is decimated by 2", "[workbench][unit]")
{
    simulation::run_history history{ 8 };
    for (step_index k = 0; k < 8; ++k)
    {
        history.append({ .step = k, .samples = { { .signal = "s", .value = static_cast<double>(k) } } });
    }
    const simulation::run_history::signal* signal = history.find("s");
    REQUIRE(signal != nullptr);
    CHECK(signal->values.size() == 8);
    CHECK(signal->decimations == 0);

    // The ninth: steps 0–3 keep 0 and 2, 4–7 stay, then 8
    history.append({ .step = 8, .samples = { { .signal = "s", .value = 8.0 } } });
    CHECK(signal->steps == std::vector<step_index>{ 0, 2, 4, 5, 6, 7, 8 });
    CHECK(signal->values == std::vector<double>{ 0, 2, 4, 5, 6, 7, 8 });
    CHECK(signal->decimations == 1);

    // It never holds more than the limit, and the newest values stay at full rate
    for (step_index k = 9; k < 1000; ++k)
    {
        history.append({ .step = k, .samples = { { .signal = "s", .value = static_cast<double>(k) } } });
        REQUIRE(signal->values.size() <= 8);
    }
    CHECK(signal->steps.front() == 0);
    CHECK(signal->steps.back() == 999);
    CHECK(signal->steps[signal->steps.size() - 2] == 998);
    CHECK(std::ranges::is_sorted(signal->steps));

    // A value at a decimated step reads the one kept before it
    const auto value = history.value_at(*signal, 1);
    REQUIRE(value);
    CHECK(value->first == 0);
}

TEST_CASE("run history: markers keep their order by step and within a step", "[workbench][unit]")
{
    simulation::run_history history;
    history.append(
        { .step = 3,
          .markers = { marker(marker_kind::contact_start, 3, "first"),
                       marker(marker_kind::left_drivable, 3, "second") } });
    history.append({ .step = 7, .markers = { marker(marker_kind::model_event, 7) } });

    // A fault for a step that was in flight, then one for an earlier step: each goes after its step's
    history.add_marker(marker(marker_kind::host_fault, 8));
    history.add_marker(marker(marker_kind::warning, 3, "third"));

    std::vector<marker_kind> kinds;
    for (const simulation::history_marker& entry : history.markers())
    {
        kinds.push_back(entry.marker.kind);
    }
    CHECK(
        kinds == std::vector{ marker_kind::contact_start,
                              marker_kind::left_drivable,
                              marker_kind::warning,
                              marker_kind::model_event,
                              marker_kind::host_fault });

    const auto at_three = history.markers_at(3);
    REQUIRE(at_three.size() == 3);
    CHECK(at_three[0].marker.message == "first");
    CHECK(at_three[2].marker.message == "third");
    CHECK(history.markers_at(5).empty());
    CHECK(history.markers_at(8).size() == 1);
}

TEST_CASE("run history: signal names follow 12 §11.3", "[workbench][unit]")
{
    CHECK(simulation::signal_name("host-a", "", "control.steering") == "host-a/control.steering");
    CHECK(simulation::signal_name("world", "actor 12", "speed") == "world/actor 12/speed");
    CHECK(simulation::timing_signal_name("", "advance_wait") == "timing.world.advance_wait");
    CHECK(simulation::timing_signal_name("host-a", "advance") == "timing.host-a.advance");
}

TEST_CASE("remote logs: records are tagged by source and taken in order", "[workbench][unit]")
{
    int wakes = 0;
    simulation::remote_logs logs{ [&] { ++wakes; }, 3 };

    logs.receive("world", frame_of({ .level = protocol::log_level::warn, .message = "one", .step_index = 4 }));
    logs.receive("host-a", frame_of({ .message = "two" }));
    CHECK(wakes == 1); // the first after a take

    std::vector<simulation::remote_log> taken = logs.take();
    REQUIRE(taken.size() == 2);
    CHECK(taken[0].source == "world");
    CHECK(taken[0].record.message == "one");
    CHECK(taken[0].record.step_index == 4);
    CHECK(taken[1].source == "host-a");
    CHECK_FALSE(taken[1].record.has_step());

    // A frame that doesn't decode, and records past the capacity, are dropped
    const std::vector<std::byte> garbage(4, std::byte{ 0x7f });
    logs.receive("world", garbage);
    for (int i = 0; i < 5; ++i)
    {
        logs.receive("world", frame_of({ .message = std::to_string(i) }));
    }
    CHECK(wakes == 2);
    taken = logs.take();
    REQUIRE(taken.size() == 3);
    CHECK(taken.front().record.message == "2");
    CHECK(logs.dropped() == 3);
}

TEST_CASE("remote logs: telemetry keeps each source's latest and wakes no one", "[workbench][unit]")
{
    int wakes = 0;
    simulation::remote_logs logs{ [&] { ++wakes; } };
    const auto telemetry_frame = [](const double resident)
    {
        protocol::telemetry telemetry;
        telemetry.counters.push_back({ .name = "tiles.resident", .value = resident });
        auto encoded = avis::network::encode_message(0, telemetry);
        REQUIRE(encoded);
        const auto bytes = encoded->span();
        return std::vector<std::byte>{ bytes.begin(), bytes.end() };
    };

    logs.receive_telemetry("world", telemetry_frame(1.0));
    logs.receive_telemetry("host-a", telemetry_frame(5.0));
    logs.receive_telemetry("world", telemetry_frame(2.0));
    logs.receive_telemetry("world", std::vector<std::byte>(4, std::byte{ 0x7f }));
    CHECK(wakes == 0);
    CHECK(logs.dropped() == 1);

    std::vector<simulation::remote_telemetry> taken = logs.take_telemetry();
    REQUIRE(taken.size() == 2);
    const auto world = std::ranges::find(taken, std::string{ "world" }, &simulation::remote_telemetry::source);
    REQUIRE(world != taken.end());
    REQUIRE(world->telemetry.counters.size() == 1);
    CHECK(world->telemetry.counters[0].value == 2.0);
    CHECK(logs.take_telemetry().empty());
    CHECK(logs.take().empty()); // telemetry isn't a log record
}
