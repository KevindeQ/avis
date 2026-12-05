// The headless stepper (docs/tasks/21-stepper-and-milestone-1.md §21.1): its command line and configuration, and
// run_steps against the fake World and a fake host over loopback sessions, with the Workbench's endpoints bound the way
// the stepper's session binds them.

#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"
#include "simulation/zenoh_endpoints.h"
#include "stepper/command_line.h"
#include "stepper/record_hashes.h"
#include "stepper/record_timings.h"
#include "stepper/stepper_configuration.h"
#include "stepper/stepper_run.h"

#include "avis/network/key_expressions.h"
#include "avis/simulation/time.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <ranges>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace keys = avis::network::keys;
namespace protocol = avis::network::protocol;
namespace stepper = avis::stepper;
namespace wsim = avis::workbench::simulation;

using avis::tests::fake_host;
using avis::tests::fake_host_options;
using avis::tests::fake_world;
using avis::tests::fake_world_options;
using avis::threading::sync_wait_result;
using namespace std::chrono_literals;

namespace
{
    constexpr std::uint64_t step_count = 100;
    constexpr std::uint64_t contact_step = 42;

    avis::result<stepper::command_line_options> parse(std::vector<std::wstring> arguments)
    {
        return stepper::parse_command_line(arguments);
    }

    // Each step: two World messages, and a host's transform and timeline events (a contact at contact_step)
    avis::tests::world_step_script world_script(const std::uint64_t step)
    {
        avis::tests::world_step_script script;
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::transform, protocol::transform_update{ .step_index = step }));
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::properties, protocol::entity_properties{ .step_index = step }));
        return script;
    }

    avis::tests::host_step_script host_script(const std::uint64_t step)
    {
        protocol::timeline_event events{ .step_index = step };
        if (step == contact_step)
        {
            events.events.push_back(
                { .kind = protocol::timeline_event_kind::contact_start, .host_id = "host-a", .name = "curb" });
        }
        avis::tests::host_step_script script;
        script.observe.messages.push_back(
            avis::tests::make_stream_message(
                keys::host_scene_channel::transform, protocol::transform_update{ .step_index = step }));
        script.observe.messages.push_back(
            avis::tests::make_stream_message(keys::host_scene_channel::event, std::move(events)));
        return script;
    }

    struct hash_line
    {
        std::string run;
        std::uint64_t step = 0;
        std::string kind;
        std::string name;
        std::uint64_t sequence = 0;
        std::string hash;
    };

    std::vector<hash_line> read_hash_lines(const std::filesystem::path& path)
    {
        std::ifstream input{ path };
        std::vector<hash_line> lines;
        std::string text;
        while (std::getline(input, text))
        {
            if (text.empty() || text.front() == '#')
            {
                continue;
            }
            std::istringstream fields{ text };
            hash_line line;
            fields >> line.run >> line.step >> line.kind >> line.name >> line.sequence >> line.hash;
            lines.push_back(std::move(line));
        }
        return lines;
    }

    // The fakes, and the Workbench's side bound to them: the World "world-0" and the host "dh-a" in the slot "host-a"
    class stepper_harness
    {
    public:
        explicit stepper_harness(avis::tests::network_fixture& fixture, avis::network::session& workbench) :
            session_{ workbench },
            session_id_{ keys::generate_session_id() },
            presence_{ avis::tests::make_liveliness(
                workbench, avis::tests::checked_key(keys::workbench_liveliness(session_id_))) }
        {
            (void)fixture;
        }

        wsim::network_run_settings settings() const
        {
            const wsim::endpoint_options endpoints{ .session_id = session_id_, .workbench_version = "stepper" };
            wsim::network_run_settings settings{ .session_id = session_id_, .communication_timeout = 2000ms };

            auto world = wsim::make_world_endpoint(session_, endpoints, "world-0");
            REQUIRE(world);
            REQUIRE(sync_wait_result((*world)->connect())->status == protocol::connect_status::ok);
            settings.peers.world = std::move(*world);

            auto host = wsim::make_host_endpoint(session_, endpoints, "dh-a", "host-a");
            REQUIRE(host);
            REQUIRE(sync_wait_result((*host)->connect())->status == protocol::connect_status::ok);
            settings.peers.hosts.push_back(std::move(*host));

            const std::int64_t timestep_ns = avis::simulation::default_delta_time.count();
            settings.request.world = { .scenario_name = "stepper",
                                       .world_setup = "world: {}",
                                       .timestep_ns = timestep_ns };
            settings.request.world.hosts.push_back(
                { .host_id = "host-a", .spawn = "spawn", .visibility_group = "shared" });
            settings.request.hosts.push_back({ .host_setup = "host: {}", .contact_mesh = { 1, 2, 3 } });
            return settings;
        }

        avis::network::session& session()
        {
            return session_;
        }

    private:
        avis::network::session& session_;
        std::string session_id_;
        avis::network::liveliness_token presence_;
    };
} // namespace

TEST_CASE("stepper: the command line", "[stepper][unit]")
{
    SECTION("the scenario and the defaults")
    {
        const auto options = parse({ L"--scenario", L"runs/a.yaml" });
        REQUIRE(options);
        CHECK(options->scenario == std::filesystem::path{ "runs/a.yaml" });
        CHECK_FALSE(options->world);
        CHECK(options->hosts.empty());
        CHECK_FALSE(options->steps);
        CHECK_FALSE(options->until_marker);
        CHECK_FALSE(options->record_hashes);
        CHECK_FALSE(options->help);
    }

    SECTION("every option, in both forms")
    {
        const auto options = parse(
            { L"--scenario=a.yaml",
              L"--world",
              L"world-1",
              L"--host",
              L"ego=dh-1",
              L"--host=other=dh-2",
              L"--steps",
              L"250",
              L"--connect",
              L"tcp/10.0.0.2:7447",
              L"--connect=tcp/10.0.0.3:7447",
              L"--configuration",
              L"ci.yaml",
              L"--record-hashes",
              L"out.tsv",
              L"--record-timings=timings.csv",
              L"--log-level",
              L"debug" });
        REQUIRE(options);
        CHECK(options->world == "world-1");
        CHECK(options->hosts == std::map<std::string, std::string>{ { "ego", "dh-1" }, { "other", "dh-2" } });
        CHECK(options->steps == 250u);
        CHECK(options->connect == std::vector<std::string>{ "tcp/10.0.0.2:7447", "tcp/10.0.0.3:7447" });
        CHECK(options->configuration == std::filesystem::path{ "ci.yaml" });
        CHECK(options->record_hashes == std::filesystem::path{ "out.tsv" });
        CHECK(options->record_timings == std::filesystem::path{ "timings.csv" });
        CHECK(options->level == avis::log_level::debug);
    }

    SECTION("--until-marker takes pause_on names")
    {
        const auto options = parse({ L"--scenario", L"a.yaml", L"--until-marker", L"contact_start,host_fault" });
        REQUIRE(options);
        REQUIRE(options->until_marker);
        CHECK(options->until_marker->contains(avis::simulation::marker_kind::contact_start));
        CHECK(options->until_marker->contains(avis::simulation::marker_kind::host_fault));
        CHECK_FALSE(options->until_marker->contains(avis::simulation::marker_kind::warning));
    }

    SECTION("--help needs nothing else")
    {
        const auto options = parse({ L"--help" });
        REQUIRE(options);
        CHECK(options->help);
        CHECK(stepper::usage().find("--record-hashes") != std::string_view::npos);
        CHECK(stepper::usage().find("--record-timings") != std::string_view::npos);
    }

    SECTION("errors")
    {
        CHECK_FALSE(parse({})); // no --scenario
        CHECK_FALSE(parse({ L"--scenario" })); // no value
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--frobnicate" })); // unknown
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--steps", L"0" })); // at least 1
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--steps", L"ten" })); // not a number
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--host", L"ego" })); // no process id
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--world", L"a b" })); // not an id
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--until-marker", L"nope" }));
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--log-level", L"loud" }));
        CHECK_FALSE(parse({ L"--scenario", L"a.yaml", L"--steps", L"5", L"--until-marker", L"contact_start" }));
    }
}

TEST_CASE("stepper: stepper.yaml", "[stepper][unit]")
{
    SECTION("the defaults")
    {
        const auto configuration = stepper::parse_stepper_configuration("{}", "stepper.yaml");
        REQUIRE(configuration);
        CHECK(configuration->lockstep.communication_timeout == 5000ms);
        CHECK(configuration->lockstep.bind_timeout == 30000ms);
        CHECK(configuration->lockstep.unload_timeout == 5000ms);
    }

    SECTION("the lockstep limits")
    {
        const auto configuration = stepper::parse_stepper_configuration(
            "lockstep:\n  communication_timeout: 2s\n  bind_timeout: 10s\n  unload_timeout: 1500ms\n", "stepper.yaml");
        REQUIRE(configuration);
        CHECK(configuration->lockstep.communication_timeout == 2000ms);
        CHECK(configuration->lockstep.bind_timeout == 10000ms);
        CHECK(configuration->lockstep.unload_timeout == 1500ms);
    }

    SECTION("an unknown key is an error")
    {
        CHECK_FALSE(stepper::parse_stepper_configuration("lockstep:\n  speed: 3\n", "stepper.yaml"));
        CHECK_FALSE(stepper::parse_stepper_configuration("workbench: {}\n", "stepper.yaml"));
    }
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "stepper: 100 steps to the end of data, with each committed step's hashes",
    "[stepper][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = step_count, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), fake_host_options{ .host_id = "dh-a", .heartbeat_interval = 100ms } };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < step_count; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    settle();

    avis::tests::temporary_directory directory;
    const std::filesystem::path hash_path = directory.path() / "stepper.tsv";
    stepper_harness bench{ *this, workbench() };
    {
        auto hashes = stepper::record_hashes::create(hash_path);
        REQUIRE(hashes);
        const stepper::run_outcome outcome = stepper::run_steps(
            bench.session(), bench.settings(), { .unload_timeout = 2000ms, .hashes = hashes->get() });
        INFO(outcome.message);
        CHECK(outcome.code == stepper::exit_code::ok);
        CHECK(outcome.committed == step_count);
        CHECK(outcome.last_step == step_count - 1);
        CHECK_FALSE(outcome.marker);
    }
    CHECK(the_world.loads() == 1);
    CHECK(host_a.loads() == 1);

    // Per step: the four stream messages in the order they're applied, then the reply
    const std::vector<hash_line> lines = read_hash_lines(hash_path);
    REQUIRE(lines.size() == step_count * 5);
    for (std::uint64_t step = 0; step < step_count; ++step)
    {
        INFO("step " << step);
        std::vector<std::string> names;
        for (std::size_t index = 0; index < 5; ++index)
        {
            const hash_line& line = lines[step * 5 + index];
            CHECK(line.run == "1");
            CHECK(line.step == step);
            CHECK(line.hash.size() == 16);
            names.push_back(line.kind + " " + line.name);
        }
        std::vector<std::string> streams(names.begin(), names.begin() + 4);
        std::ranges::sort(streams);
        CHECK(
            streams == std::vector<std::string>{ "stream host-a/event",
                                                 "stream host-a/transform",
                                                 "stream world/properties",
                                                 "stream world/transform" });
        CHECK(names[4] == "reply step_result");
        CHECK(lines[step * 5 + 4].sequence == step);
    }

    // A second run of the same scripts hashes the same; it records its timings too
    const std::filesystem::path timings_path = directory.path() / "timings.csv";
    {
        const std::filesystem::path again = directory.path() / "again.tsv";
        auto hashes = stepper::record_hashes::create(again);
        REQUIRE(hashes);
        auto timings = stepper::record_timings::create(timings_path);
        REQUIRE(timings);
        const stepper::run_outcome outcome = stepper::run_steps(
            bench.session(),
            bench.settings(),
            { .steps = 10, .unload_timeout = 2000ms, .hashes = hashes->get(), .timings = timings->get() });
        INFO(outcome.message);
        CHECK(outcome.code == stepper::exit_code::ok);
        CHECK(outcome.committed == 10);
        CHECK(outcome.stepping_time > std::chrono::nanoseconds{ 0 });
        const std::vector<hash_line> second = read_hash_lines(again);
        REQUIRE(second.size() == 50);
        for (std::size_t index = 0; index < second.size(); ++index)
        {
            INFO("line " << index);
            CHECK(second[index].name == lines[index].name);
            CHECK(second[index].hash == lines[index].hash);
        }
    }

    // Per step: the step's time, then each source's stream bytes and messages (two each, header included)
    std::ifstream timings_file{ timings_path };
    std::string line;
    REQUIRE(std::getline(timings_file, line));
    CHECK(line == "run,step,process,item,value");
    std::map<std::uint64_t, std::map<std::string, std::uint64_t>> values;
    while (std::getline(timings_file, line))
    {
        std::vector<std::string> fields;
        for (const auto field : std::views::split(line, ','))
        {
            fields.emplace_back(field.begin(), field.end());
        }
        REQUIRE(fields.size() == 5);
        CHECK(fields[0] == "1");
        values[std::stoull(fields[1])][fields[2] + " " + fields[3]] = std::stoull(fields[4]);
    }
    REQUIRE(values.size() == 10);
    for (const auto& [step, items] : values)
    {
        INFO("step " << step);
        CHECK(items.contains("stepper step_us"));
        CHECK(items.at("stepper stream_messages.world") == 2);
        CHECK(items.at("stepper stream_messages.host-a") == 2);
        CHECK(items.at("stepper stream_bytes.world") > 2 * 24);
        CHECK(items.at("stepper stream_bytes.host-a") > 2 * 24);
    }
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "stepper: --until-marker stops at the scripted marker's step", "[stepper][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = step_count, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), fake_host_options{ .host_id = "dh-a", .heartbeat_interval = 100ms } };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < step_count; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    settle();

    stepper_harness bench{ *this, workbench() };
    const std::vector<std::string> kinds{ "contact_start" };
    auto until = avis::simulation::pause_set::from_strings(kinds);
    REQUIRE(until);
    const stepper::run_outcome outcome =
        stepper::run_steps(bench.session(), bench.settings(), { .until_marker = *until, .unload_timeout = 2000ms });
    INFO(outcome.message);
    CHECK(outcome.code == stepper::exit_code::ok);
    CHECK(outcome.last_step == contact_step);
    CHECK(outcome.committed == contact_step + 1);
    REQUIRE(outcome.marker);
    CHECK(outcome.marker->kind == avis::simulation::marker_kind::contact_start);
    CHECK(outcome.marker->step == contact_step);
    CHECK(outcome.marker->name == "curb");
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "stepper: a host fault ends the run with the fault exit code", "[stepper][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = step_count, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), fake_host_options{ .host_id = "dh-a", .heartbeat_interval = 100ms } };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 5; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    avis::tests::host_step_script faulted = host_script(5);
    faulted.advance.fault = "the model stopped";
    host_a.script_step(5, std::move(faulted));
    settle();

    stepper_harness bench{ *this, workbench() };
    const stepper::run_outcome outcome =
        stepper::run_steps(bench.session(), bench.settings(), { .unload_timeout = 2000ms });
    INFO(outcome.message);
    CHECK(outcome.code == stepper::exit_code::fault);
    CHECK(outcome.committed == 5);
    CHECK(outcome.last_step == 4u);
    // The step and the status once, though the coordinator's message has them too
    CHECK(outcome.message.starts_with("step 5: "));
    CHECK(outcome.message.ends_with("host_fault: the model stopped"));
    CHECK(outcome.message.find("step 5: ", 1) == std::string::npos);
}
