// The World's configuration and command line (docs/tasks/19-world.md §19.1): world.yaml's example and defaults,
// errors with their key paths, path resolution, the command line and its overrides, debug mode, and the crash
// handler's minidump

#include "helpers/temporary_directory.h"
#include "world/command_line.h"
#include "world/crash_handler.h"
#include "world/world_configuration.h"

#include "avis/io/error.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace avis::world;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace
{
    // 01 §7's example world.yaml, as written there
    constexpr const char* design_example = R"(
world_id: world-0
worlds:
  roots: ["E:/avis/worlds"]                 # world asset packs (04a §6)
datasets:
  roots: ["E:/datasets/kitti360-avis"]     # sequence packs as <root>/<recording id>/ (04 §4.1), for recorded frames and sensor checks only
zenoh:
  mode: peer                                # peer | client
  connect: []
  listen: []
  scouting:
    multicast:
      enabled: true                         # answer scouting requests
      autoconnect: []                       # never initiate; the Workbench scouts and connects
  shared_memory:
    enabled: false                          # 02 §2.1; on once the World and the hosts run end to end (task 21)
    provider_size: 256MiB                   # the shared-memory pool; a full pool falls back to the heap
lockstep:
  host_communication_timeout: 5s
  long_step_notice: 2s
world_store:
  memory_budget: 8GiB
  prefetch_horizon: 2s
gpu:
  adapter: auto                             # or an adapter LUID or name
runtime:
  io_threads: 2
  parallel_workers: 0                       # 0 = max(1, hardware_concurrency - 2)
  thread_pool_capacity: 0
logging:
  level: info
  file: "./logs/world.log"
debug:
  enabled: false
  zenoh_lease: 1h
)";

    avis::result<world_configuration> parse(const std::string& yaml)
    {
        return parse_world_configuration(yaml, "world.yaml");
    }

    std::string read_prefix(const std::filesystem::path& path, const std::size_t size)
    {
        std::ifstream file{ path, std::ios::binary };
        std::string text(size, ' ');
        file.read(text.data(), static_cast<std::streamsize>(size));
        text.resize(static_cast<std::size_t>(file.gcount()));
        return text;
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

TEST_CASE("the design's example world.yaml parses to the values it gives", "[world][unit]")
{
    const auto configuration = parse(design_example);
    REQUIRE(configuration);
    CHECK(configuration->world_id == "world-0");
    CHECK(configuration->world_roots == std::vector<std::filesystem::path>{ "E:/avis/worlds" });
    CHECK(configuration->dataset_roots == std::vector<std::filesystem::path>{ "E:/datasets/kitti360-avis" });
    CHECK(configuration->zenoh.mode == avis::network::session_mode::peer);
    CHECK(configuration->zenoh.scouting.multicast_enabled);
    CHECK(configuration->zenoh.scouting.autoconnect == std::vector<std::string>{});
    CHECK_FALSE(configuration->zenoh.shared_memory.enabled);
    CHECK(configuration->zenoh.shared_memory.provider_size == std::size_t{ 256 } << 20);
    CHECK(configuration->lockstep.host_communication_timeout == 5s);
    CHECK(configuration->lockstep.long_step_notice == 2s);
    CHECK(configuration->world_store.memory_budget == std::uint64_t{ 8 } << 30);
    CHECK(configuration->world_store.prefetch_horizon == 2s);
    CHECK(configuration->gpu.adapter == "auto");
    CHECK(configuration->runtime.io.threads == 2);
    CHECK(configuration->runtime.parallel.workers == 0);
    CHECK(configuration->runtime.logging.default_level == avis::log_level::info);
    CHECK(configuration->runtime.logging.file == std::filesystem::path{ "./logs/world.log" });
    CHECK(configuration->runtime.logging.console);
    CHECK_FALSE(configuration->debug.enabled);
    CHECK(configuration->debug.zenoh_lease == 1h);
}

TEST_CASE("the checked-in data/world.yaml parses", "[world][unit]")
{
    const std::filesystem::path path = std::filesystem::path{ AVIS_TEST_DATA_DIRECTORY } / "world.yaml";
    const auto configuration = load_world_configuration(path);
    REQUIRE(configuration);
    CHECK(configuration->world_id == world_configuration::default_world_id);
    CHECK(configuration->world_roots.size() == 1);
    CHECK(configuration->dataset_roots.size() == 1);
    CHECK(configuration->zenoh.scouting.autoconnect == std::vector<std::string>{});
    CHECK(configuration->runtime.logging.console);

    // Its other values are the defaults
    world_configuration defaults;
    defaults.world_roots = configuration->world_roots;
    defaults.dataset_roots = configuration->dataset_roots;
    defaults.runtime.logging.file = configuration->runtime.logging.file;
    CHECK(*configuration == defaults);
    // The log file is resolved next to the file
    CHECK(
        configuration->runtime.logging.file ==
        (std::filesystem::path{ AVIS_TEST_DATA_DIRECTORY } / "logs/world.log").lexically_normal());
}

TEST_CASE("missing sections and keys keep the World's defaults", "[world][unit]")
{
    const auto empty = parse("");
    REQUIRE(empty);
    CHECK(*empty == world_configuration{});

    const world_configuration& defaults = *empty;
    CHECK(defaults.world_id == "world-0");
    CHECK(defaults.world_roots.empty());
    CHECK(defaults.dataset_roots.empty());
    CHECK(defaults.zenoh.scouting.autoconnect == std::vector<std::string>{}); // answers scouting, connects to nobody
    CHECK_FALSE(defaults.zenoh.lease);
    CHECK(defaults.lockstep.host_communication_timeout == 5s);
    CHECK(defaults.lockstep.long_step_notice == 2s);
    CHECK(defaults.world_store.memory_budget == std::uint64_t{ 8 } << 30);
    CHECK(defaults.world_store.prefetch_horizon == 2s);
    CHECK(defaults.gpu.adapter == "auto");
    CHECK(defaults.runtime.io.threads == 2);
    CHECK(defaults.runtime.logging.console);
    CHECK(defaults.runtime.logging.file == std::filesystem::path{ "logs/world.log" });
    CHECK_FALSE(defaults.debug.enabled);
    CHECK(defaults.debug.zenoh_lease == 1h);

    // A section with some keys keeps the defaults of the others
    const auto partial = parse("lockstep:\n  long_step_notice: 500ms\nruntime:\n  parallel_workers: 3\n");
    REQUIRE(partial);
    CHECK(partial->lockstep.long_step_notice == 500ms);
    CHECK(partial->lockstep.host_communication_timeout == 5s);
    CHECK(partial->runtime.parallel.workers == 3);
    CHECK(partial->runtime.io.threads == 2);

    // What the file says wins over the World's own defaults
    const auto explicit_values = parse(
        "runtime: { io_threads: 1 }\nlogging: { console: false, file: other.log }\n"
        "zenoh: { scouting: { multicast: { autoconnect: [peer] } } }\n");
    REQUIRE(explicit_values);
    CHECK(explicit_values->runtime.io.threads == 1);
    CHECK_FALSE(explicit_values->runtime.logging.console);
    CHECK(explicit_values->runtime.logging.file == std::filesystem::path{ "other.log" });
    CHECK(explicit_values->zenoh.scouting.autoconnect == std::vector<std::string>{ "peer" });
}

TEST_CASE("a bad value is reported with the file, its position and its key path", "[world][unit]")
{
    struct bad_case
    {
        std::string yaml;
        std::string message;
    };
    const std::vector<bad_case> cases{
        { "world_id: world 0\n",
          "world.yaml:1:11: world_id: expected letters, digits, '_' and '-' only, got 'world 0'" },
        { "world_id: [a]\n", "world.yaml:1:11: world_id: expected a string, got a sequence" },
        { "worlds:\n  roots: E:/worlds\n", "world.yaml:2:10: worlds.roots: expected a sequence, got a scalar" },
        { "worlds: [E:/worlds]\n", "world.yaml:1:9: worlds: expected a mapping, got a sequence" },
        { "worlds:\n  root: [E:/worlds]\n", "world.yaml:2:3: worlds.root: unknown key" },
        { "datasets:\n  roots: [1, [2]]\n", "world.yaml:2:14: datasets.roots[1]: expected a string, got a sequence" },
        { "lockstep:\n  host_communication_timeout: 5\n",
          "world.yaml:2:31: lockstep.host_communication_timeout: expected a positive duration such as 500ms, 5s, "
          "2min or 1h, got '5'" },
        { "lockstep:\n  long_step_notice: 0s\n",
          "world.yaml:2:21: lockstep.long_step_notice: expected a positive duration such as 500ms, 5s, 2min or 1h, "
          "got '0s'" },
        { "lockstep:\n  timeout: 5s\n", "world.yaml:2:3: lockstep.timeout: unknown key" },
        { "world_store:\n  memory_budget: 8GB\n",
          "world.yaml:2:18: world_store.memory_budget: expected a positive size such as 4096, 64KiB, 256MiB or 8GiB, "
          "got '8GB'" },
        { "world_store:\n  prefetch_horizon: 2.5s\n",
          "world.yaml:2:21: world_store.prefetch_horizon: expected a positive duration such as 500ms, 5s, 2min or 1h, "
          "got '2.5s'" },
        { "gpu:\n  adapter: ''\n",
          "world.yaml:2:12: gpu.adapter: expected auto, an adapter's LUID or a part of its name" },
        { "debug:\n  enabled: maybe\n", "world.yaml:2:12: debug.enabled: expected true or false, got 'maybe'" },
        { "debug:\n  zenoh_lease: forever\n",
          "world.yaml:2:16: debug.zenoh_lease: expected a positive duration such as 500ms, 5s, 2min or 1h, got "
          "'forever'" },
        { "world_idd: world-1\n", "world.yaml:1:1: world_idd: unknown key" },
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
    CHECK_THAT(zenoh.error().message, ContainsSubstring("world.yaml:2:9: zenoh.mode"));
    const auto runtime = parse("runtime:\n  io_threads: many\n");
    REQUIRE_FALSE(runtime);
    CHECK_THAT(runtime.error().message, ContainsSubstring("world.yaml:2:15: runtime.io_threads"));
    const auto not_yaml = parse("world_id: [\n");
    REQUIRE_FALSE(not_yaml);
    CHECK_THAT(not_yaml.error().message, ContainsSubstring("world.yaml:"));
}

TEST_CASE("relative paths are resolved against the configuration file's directory", "[world][unit]")
{
    const avis::tests::temporary_directory directory;
    const std::filesystem::path path = directory.file("world.yaml");
    write_text(
        path,
        "worlds: { roots: [worlds, \"D:/absolute/worlds\"] }\ndatasets: { roots: [../packs] }\n"
        "logging: { file: logs/w.log }\n");
    const auto configuration = load_world_configuration(path);
    REQUIRE(configuration);
    const std::filesystem::path base = std::filesystem::absolute(directory.path());
    CHECK(
        configuration->world_roots ==
        std::vector<std::filesystem::path>{ (base / "worlds").lexically_normal(), "D:/absolute/worlds" });
    CHECK(configuration->dataset_roots == std::vector<std::filesystem::path>{ (base / "../packs").lexically_normal() });
    CHECK(configuration->runtime.logging.file == (base / "logs/w.log").lexically_normal());
}

TEST_CASE("a missing or malformed configuration file is an error naming it", "[world][unit]")
{
    const avis::tests::temporary_directory directory;
    const auto missing = load_world_configuration(directory.file("world.yaml"));
    REQUIRE_FALSE(missing);
    CHECK(avis::io::is_error(missing.error(), avis::io::error_kind::not_found));
    CHECK_THAT(missing.error().message, ContainsSubstring("world.yaml"));

    const std::filesystem::path malformed = directory.file("bad.yaml");
    write_text(malformed, "gpu:\n  adapter: [x]\n");
    const auto failed = load_world_configuration(malformed);
    REQUIRE_FALSE(failed);
    CHECK(failed.error().domain == avis::error_domain::parse);
    CHECK_THAT(failed.error().message, ContainsSubstring("bad.yaml:2:12: gpu.adapter"));

    CHECK(default_configuration_path("D:/bin/world") == std::filesystem::path{ "D:/bin/world/world.yaml" });
}

TEST_CASE("the command line reads 05 §12's options", "[world][unit]")
{
    const auto none = parse_arguments({});
    REQUIRE(none);
    CHECK_FALSE(none->configuration);
    CHECK_FALSE(none->world_id);
    CHECK_FALSE(none->level);
    CHECK_FALSE(none->record_hashes);
    CHECK_FALSE(none->debug);
    CHECK_FALSE(none->help);

    const auto all = parse_arguments(
        { L"--configuration",
          L"C:/w/world.yaml",
          L"--world-id=world-7",
          L"--log-level",
          L"debug",
          L"--record-hashes=hashes.yaml",
          L"--debug" });
    REQUIRE(all);
    CHECK(all->configuration == std::filesystem::path{ L"C:/w/world.yaml" });
    CHECK(all->world_id == "world-7");
    CHECK(all->level == avis::log_level::debug);
    CHECK(all->record_hashes == std::filesystem::path{ L"hashes.yaml" });
    CHECK(all->debug);

    // The last one wins; non-ASCII paths survive
    const auto repeated =
        parse_arguments({ L"--configuration=a.yaml", L"--configuration", L"C:/\u00e9t\u00e9/w.yaml" });
    REQUIRE(repeated);
    CHECK(repeated->configuration == std::filesystem::path{ L"C:/\u00e9t\u00e9/w.yaml" });

    const auto help = parse_arguments({ L"--help" });
    REQUIRE(help);
    CHECK(help->help);
    CHECK_THAT(std::string{ usage() }, ContainsSubstring("--record-hashes"));

    struct bad_case
    {
        std::vector<std::wstring> arguments;
        std::string message;
    };
    const std::vector<bad_case> cases{
        { { L"--configuration" }, "--configuration needs a value" },
        { { L"--world-id=" }, "--world-id needs a value" },
        { { L"--world-id", L"world/1" }, "--world-id: expected letters, digits, '_' and '-' only, got 'world/1'" },
        { { L"--log-level", L"verbose" }, "--log-level: expected trace, debug, info, warn or error, got 'verbose'" },
        { { L"--session", L"s" }, "unknown argument '--session' (see --help)" },
        { { L"world.yaml" }, "unknown argument 'world.yaml' (see --help)" },
    };
    for (const bad_case& bad : cases)
    {
        const auto options = parse_arguments(bad.arguments);
        REQUIRE_FALSE(options);
        CHECK(options.error().domain == avis::error_domain::generic);
        CHECK(options.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
        CHECK_THAT(options.error().message, Equals(bad.message));
    }
}

TEST_CASE("the command line overrides the file", "[world][unit]")
{
    const auto file = parse("world_id: world-0\nlogging:\n  level: warn\n  levels: { rhi: trace }\n");
    REQUIRE(file);

    const auto unchanged = apply_command_line(*file, {});
    CHECK(unchanged == *file);

    command_line_options options;
    options.world_id = "world-9";
    options.level = avis::log_level::debug;
    options.debug = true;
    options.record_hashes = "hashes.yaml"; // not configuration
    const world_configuration overridden = apply_command_line(*file, options);
    CHECK(overridden.world_id == "world-9");
    CHECK(overridden.runtime.logging.default_level == avis::log_level::debug);
    CHECK(overridden.runtime.logging.levels.empty()); // --log-level is for every logger
    CHECK(overridden.debug.enabled);
    CHECK(overridden.lockstep == file->lockstep);
}

TEST_CASE("debug mode raises the Zenoh lease", "[world][unit]")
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

TEST_CASE("the crash handler's minidump is written to the log directory", "[world][unit]")
{
    const avis::tests::temporary_directory directory;
    const std::filesystem::path logs = directory.file("logs");
    const auto dump = write_minidump(logs, "world-test");
    REQUIRE(dump);
    CHECK(dump->parent_path() == logs);
    CHECK(dump->filename().string().starts_with("world-test_"));
    CHECK(dump->extension() == ".dmp");
    REQUIRE(std::filesystem::is_regular_file(*dump));
    // A minidump starts with its signature, "MDMP"
    CHECK(read_prefix(*dump, 4) == "MDMP");
}
