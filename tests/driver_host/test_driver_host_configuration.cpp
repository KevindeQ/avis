// The Driver Host's configuration and command line (docs/tasks/20-driver-host.md §20.1): driver_host.yaml's example and
// defaults, errors with their key paths, path resolution, the command line and its overrides, and debug mode

#include "driver_host/command_line.h"
#include "driver_host/driver_host_configuration.h"
#include "helpers/temporary_directory.h"

#include "avis/io/error.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace avis::driver_host;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace
{
    // 01 §7's example driver_host.yaml, as written there
    constexpr const char* design_example = R"(
host_id: host-a
zenoh:
  mode: peer
  scouting: { multicast: { enabled: true, autoconnect: [] } }
  shared_memory: { enabled: true }
runtime:
  io_threads: 1
  parallel_workers: 0
logging:
  level: info
  file: "./logs/driver_host.log"
tile_cache:
  path: "./cache/tiles"
  size_limit: 4GiB
debug:
  enabled: false                            # 05a §9; also on when started under a debugger
  zenoh_lease: 1h
watchdog:
  hang_dump_after: 60s                      # minidump when one model call runs this long; off in debug mode
)";

    avis::result<driver_host_configuration> parse(const std::string& yaml)
    {
        return parse_driver_host_configuration(yaml, "driver_host.yaml");
    }

    void write_text(const std::filesystem::path& path, const std::string& text)
    {
        std::ofstream file{ path, std::ios::binary };
        file << text;
    }

    avis::result<command_line_options> parse_arguments(const std::vector<std::wstring>& arguments)
    {
        return parse_command_line(arguments);
    }
} // namespace

TEST_CASE("the design's example driver_host.yaml parses to the values it gives", "[driver_host][unit]")
{
    const auto configuration = parse(design_example);
    REQUIRE(configuration);
    CHECK(configuration->host_id == "host-a");
    CHECK(configuration->zenoh.mode == avis::network::session_mode::peer);
    CHECK(configuration->zenoh.scouting.multicast_enabled);
    CHECK(configuration->zenoh.scouting.autoconnect == std::vector<std::string>{});
    CHECK(configuration->zenoh.shared_memory.enabled);
    CHECK(configuration->runtime.io.threads == 1);
    CHECK(configuration->runtime.parallel.workers == 0);
    CHECK(configuration->runtime.logging.default_level == avis::log_level::info);
    CHECK(configuration->runtime.logging.file == std::filesystem::path{ "./logs/driver_host.log" });
    CHECK(configuration->runtime.logging.console);
    CHECK(configuration->tile_cache.path == std::filesystem::path{ "./cache/tiles" });
    CHECK(configuration->tile_cache.size_limit == std::uint64_t{ 4 } << 30);
    CHECK_FALSE(configuration->debug.enabled);
    CHECK(configuration->debug.zenoh_lease == 1h);
    CHECK(configuration->watchdog.hang_dump_after == 60s);
}

TEST_CASE("the checked-in data/driver_host.yaml parses to the defaults, with shared memory on", "[driver_host][unit]")
{
    const std::filesystem::path data{ AVIS_TEST_DATA_DIRECTORY };
    const auto configuration = load_driver_host_configuration(data / "driver_host.yaml");
    REQUIRE(configuration);

    // With its paths resolved next to the file
    driver_host_configuration defaults;
    resolve_paths(defaults, data);
    // On in the deployed file since task 21.5; off without it, so a missing key never reserves the pool
    defaults.zenoh.shared_memory.enabled = true;
    CHECK(*configuration == defaults);
    CHECK(configuration->tile_cache.path == (data / "cache/tiles").lexically_normal());
    CHECK(configuration->runtime.logging.file == (data / "logs/driver_host.log").lexically_normal());
}

TEST_CASE("missing sections and keys keep the Driver Host's defaults", "[driver_host][unit]")
{
    const auto empty = parse("");
    REQUIRE(empty);
    CHECK(*empty == driver_host_configuration{});
    CHECK(empty->host_id == "host-a");
    CHECK(empty->zenoh.scouting.autoconnect == std::vector<std::string>{}); // answers scouting, connects to nobody
    CHECK_FALSE(empty->zenoh.lease);
    CHECK(empty->runtime.io.threads == 1);
    CHECK(empty->runtime.logging.console);
    CHECK(empty->runtime.logging.file == std::filesystem::path{ "logs/driver_host.log" });
    CHECK(empty->tile_cache.path == std::filesystem::path{ "cache/tiles" });
    CHECK(empty->tile_cache.size_limit == std::uint64_t{ 4 } << 30);
    CHECK_FALSE(empty->debug.enabled);
    CHECK(empty->debug.zenoh_lease == 1h);
    CHECK(empty->watchdog.hang_dump_after == 60s);

    // A section with some keys keeps the defaults of the others
    const auto partial = parse("tile_cache:\n  size_limit: 1MiB\nruntime:\n  parallel_workers: 3\n");
    REQUIRE(partial);
    CHECK(partial->tile_cache.size_limit == std::uint64_t{ 1 } << 20);
    CHECK(partial->tile_cache.path == std::filesystem::path{ "cache/tiles" });
    CHECK(partial->runtime.parallel.workers == 3);
    CHECK(partial->runtime.io.threads == 1);

    // What the file says wins over the host's own defaults
    const auto explicit_values = parse(
        "runtime: { io_threads: 2 }\nlogging: { console: false, file: other.log }\n"
        "zenoh: { scouting: { multicast: { autoconnect: [peer] } } }\n");
    REQUIRE(explicit_values);
    CHECK(explicit_values->runtime.io.threads == 2);
    CHECK_FALSE(explicit_values->runtime.logging.console);
    CHECK(explicit_values->runtime.logging.file == std::filesystem::path{ "other.log" });
    CHECK(explicit_values->zenoh.scouting.autoconnect == std::vector<std::string>{ "peer" });
}

TEST_CASE("the testing section exists only in builds with the test models", "[driver_host][unit]")
{
    const auto empty = parse("");
    REQUIRE(empty);
    CHECK(empty->testing.observe_delay == 0ms);

    const auto slow = parse("testing:\n  observe_delay: 20ms\n");
#ifdef AVIS_BUILD_TEST_MODELS
    REQUIRE(slow);
    CHECK(slow->testing.observe_delay == 20ms);
    const auto unknown = parse("testing:\n  advance_delay: 20ms\n");
    REQUIRE_FALSE(unknown);
    CHECK_THAT(unknown.error().message, ContainsSubstring("testing.advance_delay: unknown key"));
#else
    REQUIRE_FALSE(slow);
    CHECK_THAT(slow.error().message, ContainsSubstring("testing"));
#endif
}

TEST_CASE("a bad value is reported with driver_host.yaml, its position and its key path", "[driver_host][unit]")
{
    struct bad_case
    {
        std::string yaml;
        std::string message;
    };
    const std::vector<bad_case> cases{
        { "host_id: host/a\n",
          "driver_host.yaml:1:10: host_id: expected letters, digits, '_' and '-' only, got 'host/a'" },
        { "tile_cache: here\n", "driver_host.yaml:1:13: tile_cache: expected a mapping, got a scalar" },
        { "tile_cache:\n  path: ''\n", "driver_host.yaml:2:9: tile_cache.path: expected a directory" },
        { "tile_cache:\n  size_limit: 4GB\n",
          "driver_host.yaml:2:15: tile_cache.size_limit: expected a positive size such as 4096, 64KiB, 256MiB or "
          "8GiB, got '4GB'" },
        { "tile_cache:\n  limit: 4GiB\n", "driver_host.yaml:2:3: tile_cache.limit: unknown key" },
        { "watchdog:\n  hang_dump_after: 0s\n",
          "driver_host.yaml:2:20: watchdog.hang_dump_after: expected a positive duration such as 500ms, 5s, 2min or "
          "1h, got '0s'" },
        { "watchdog:\n  enabled: true\n", "driver_host.yaml:2:3: watchdog.enabled: unknown key" },
        { "debug:\n  enabled: maybe\n", "driver_host.yaml:2:12: debug.enabled: expected true or false, got 'maybe'" },
        { "debug:\n  lease: 1h\n", "driver_host.yaml:2:3: debug.lease: unknown key" },
        { "lockstep: {}\n", "driver_host.yaml:1:1: lockstep: unknown key" }, // the World's
        { "[a]: 1\n", "driver_host.yaml:1:1: expected a section name" },
    };
    for (const bad_case& bad : cases)
    {
        INFO(bad.yaml);
        const auto configuration = parse(bad.yaml);
        REQUIRE_FALSE(configuration);
        CHECK(configuration.error().domain == avis::error_domain::parse);
        CHECK_THAT(configuration.error().message, Equals(bad.message));
    }

    // The library's sections keep their own messages, with the file in front
    const auto zenoh = parse("zenoh:\n  mode: router\n");
    REQUIRE_FALSE(zenoh);
    CHECK_THAT(zenoh.error().message, ContainsSubstring("driver_host.yaml:2:9: zenoh.mode"));
    const auto runtime = parse("runtime:\n  io_threads: many\n");
    REQUIRE_FALSE(runtime);
    CHECK_THAT(runtime.error().message, ContainsSubstring("driver_host.yaml:2:15: runtime.io_threads"));
}

TEST_CASE("the Driver Host's relative paths are resolved against its file's directory", "[driver_host][unit]")
{
    const avis::tests::temporary_directory directory;
    const std::filesystem::path path = directory.file("driver_host.yaml");
    write_text(path, "tile_cache: { path: ../tiles }\nlogging: { file: logs/h.log }\n");
    const auto configuration = load_driver_host_configuration(path);
    REQUIRE(configuration);
    const std::filesystem::path base = std::filesystem::absolute(directory.path());
    CHECK(configuration->tile_cache.path == (base / "../tiles").lexically_normal());
    CHECK(configuration->runtime.logging.file == (base / "logs/h.log").lexically_normal());

    write_text(path, "tile_cache: { path: \"D:/absolute/tiles\" }\n");
    const auto absolute = load_driver_host_configuration(path);
    REQUIRE(absolute);
    CHECK(absolute->tile_cache.path == std::filesystem::path{ "D:/absolute/tiles" });

    const auto missing = load_driver_host_configuration(directory.file("missing.yaml"));
    REQUIRE_FALSE(missing);
    CHECK(avis::io::is_error(missing.error(), avis::io::error_kind::not_found));
    CHECK_THAT(missing.error().message, ContainsSubstring("missing.yaml"));

    CHECK(default_configuration_path("D:/bin/host") == std::filesystem::path{ "D:/bin/host/driver_host.yaml" });
}

TEST_CASE("the command line reads 05a §10's options", "[driver_host][unit]")
{
    const auto none = parse_arguments({});
    REQUIRE(none);
    CHECK_FALSE(none->configuration);
    CHECK_FALSE(none->id);
    CHECK_FALSE(none->level);
    CHECK_FALSE(none->record_hashes);
    CHECK_FALSE(none->debug);
    CHECK_FALSE(none->help);

    const auto all = parse_arguments(
        { L"--configuration=h.yaml",
          L"--host-id",
          L"host-7",
          L"--log-level=trace",
          L"--record-hashes",
          L"h.tsv",
          L"--debug" });
    REQUIRE(all);
    CHECK(all->configuration == std::filesystem::path{ L"h.yaml" });
    CHECK(all->id == "host-7");
    CHECK(all->level == avis::log_level::trace);
    CHECK(all->record_hashes == std::filesystem::path{ L"h.tsv" });
    CHECK(all->debug);

    const auto help = parse_arguments({ L"--help" });
    REQUIRE(help);
    CHECK(help->help);
    CHECK_THAT(std::string{ usage() }, ContainsSubstring("--host-id"));

    // The World's id option isn't the host's
    const auto world_id = parse_arguments({ L"--world-id=world-1" });
    REQUIRE_FALSE(world_id);
    CHECK_THAT(world_id.error().message, Equals("unknown argument '--world-id=world-1' (see --help)"));
    const auto bad_id = parse_arguments({ L"--host-id=host 7" });
    REQUIRE_FALSE(bad_id);
    CHECK_THAT(bad_id.error().message, Equals("--host-id: expected letters, digits, '_' and '-' only, got 'host 7'"));
}

TEST_CASE("the Driver Host's command line overrides its file", "[driver_host][unit]")
{
    const auto file = parse("host_id: host-b\nlogging:\n  level: warn\n  levels: { network: trace }\n");
    REQUIRE(file);
    CHECK(apply_command_line(*file, {}) == *file);

    command_line_options options;
    options.id = "host-9";
    options.level = avis::log_level::debug;
    options.debug = true;
    const driver_host_configuration overridden = apply_command_line(*file, options);
    CHECK(overridden.host_id == "host-9");
    CHECK(overridden.runtime.logging.default_level == avis::log_level::debug);
    CHECK(overridden.runtime.logging.levels.empty()); // --log-level is for every logger
    CHECK(overridden.debug.enabled);
    CHECK(overridden.tile_cache == file->tile_cache);
}

TEST_CASE("the Driver Host's debug mode raises the Zenoh lease", "[driver_host][unit]")
{
    auto configuration = parse("zenoh: { lease: 10s }\ndebug: { zenoh_lease: 2h }\n");
    REQUIRE(configuration);
    CHECK_FALSE(debug_mode(*configuration, false));
    CHECK(debug_mode(*configuration, true)); // started under a debugger
    CHECK(effective_session_configuration(*configuration).lease == 10s);

    configuration->debug.enabled = true;
    CHECK(debug_mode(*configuration, false));
    const auto zenoh = effective_session_configuration(*configuration);
    CHECK(zenoh.lease == 2h);
    CHECK(zenoh.scouting.autoconnect == configuration->zenoh.scouting.autoconnect);
}
