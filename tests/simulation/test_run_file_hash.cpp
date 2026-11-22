// Hashes and changed files (docs/tasks/15-scenario.md §15.4)

#include "avis/simulation/run_file_hash.h"
#include "avis/simulation/run_files_yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>
#include <xxhash.h>

using namespace avis::simulation;

namespace
{
    std::vector<std::byte> bytes_of(const std::string_view text)
    {
        std::vector<std::byte> bytes(text.size());
        std::ranges::transform(text, bytes.begin(), [](const char c) { return static_cast<std::byte>(c); });
        return bytes;
    }

    constexpr std::string_view world_text = R"(avis_world_setup: 1
world: { id: synthetic_small }
window: { start: 0s, end: 30s }
spawns:
  - { name: start, pose: { position: [0, 0], yaw: 0deg } }
)";

    constexpr std::string_view contact_mesh = "contact mesh bytes";
    constexpr std::string_view display_model = "display model bytes";

    std::string host_text(const std::string_view contact_hash, const std::string_view display_hash)
    {
        return std::format(
            R"(avis_host_setup: 1
vehicle:
  contact_mesh: {{ file: contact.glb, hash: {} }}
  display_model: {{ file: display.glb, hash: {} }}
model: {{ name: example_lane_follower }}
)",
            contact_hash,
            display_hash);
    }

    std::string scenario_text(const std::string_view world_hash, const std::string_view host_hash)
    {
        return std::format(
            R"(avis_scenario: 2
simulation: {{}}
world: {{ setup: world.yaml, hash: {} }}
hosts:
  - {{ id: host-a, setup: host.yaml, hash: {}, spawn: start }}
)",
            world_hash,
            host_hash);
    }

    // A run as load_run would read it, from texts
    run_files make_run(const std::string& scenario, const std::string& host)
    {
        run_files run;
        run.scenario_file.path = "scenario.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario;
        run.scenario_file.parsed = parse_scenario(scenario, "scenario.avis.yaml");
        REQUIRE(run.scenario_file.parsed.ok());

        auto& world = run.world_file.emplace();
        world.path = "world.yaml";
        world.read = true;
        world.text = world_text;
        world.parsed = parse_world_setup(world.text, "world.yaml");
        REQUIRE(world.parsed.ok());

        loaded_host& h = run.hosts.emplace_back();
        h.id = "host-a";
        h.setup.path = "host.yaml";
        h.setup.read = true;
        h.setup.text = host;
        h.setup.parsed = parse_host_setup(host, "host.yaml", "host-a");
        REQUIRE(h.setup.parsed.ok());
        h.contact_mesh = loaded_mesh{ "contact.glb", true, bytes_of(contact_mesh) };
        h.display_model = loaded_mesh{ "display.glb", true, bytes_of(display_model) };
        return run;
    }

    // A run whose every pin matches
    run_files pinned_run()
    {
        const std::string host = host_text(content_hash_text(contact_mesh), content_hash_text(display_model));
        return make_run(scenario_text(content_hash_text(world_text), content_hash_text(host)), host);
    }

    const pin_status& pin(const std::vector<pin_status>& pins, const std::string_view path)
    {
        const auto found = std::ranges::find_if(pins, [&](const pin_status& p) { return p.path == path; });
        REQUIRE(found != pins.end());
        return *found;
    }
} // namespace

TEST_CASE("run file hash: content_hash is xxh3-64 over the bytes", "[simulation][unit]")
{
    // XXH3-64's published value for the empty input
    CHECK(content_hash(std::string_view{}) == 0x2D06800538D394C2ULL);
    CHECK(content_hash_text(std::string_view{}) == "2d06800538d394c2");

    const std::string_view text = "avis_host_setup: 1\n";
    CHECK(content_hash(text) == XXH3_64bits(text.data(), text.size()));
    CHECK(content_hash(bytes_of(text)) == content_hash(text));
    CHECK(content_hash_text(bytes_of(text)) == content_hash_text(text));
    CHECK(content_hash_text(text).size() == 16);
    CHECK(content_hash("avis_host_setup: 2\n") != content_hash(text));
}

TEST_CASE("run file hash: an unchanged run has no changed pin", "[simulation][unit]")
{
    const run_files run = pinned_run();
    const std::vector<pin_status> pins = check_pins(run);
    REQUIRE(pins.size() == 4);
    CHECK(pins[0].path == "world.hash");
    CHECK(pins[1].path == "hosts[0].hash");
    CHECK(pins[2].path == "host-a.vehicle.contact_mesh.hash");
    CHECK(pins[3].path == "host-a.vehicle.display_model.hash");
    for (const pin_status& p : pins)
    {
        INFO(p.path);
        CHECK(p.state == pin_state::matches);
        CHECK(p.pinned == p.actual);
    }
    CHECK_FALSE(has_changed_pins(pins));
}

TEST_CASE("run file hash: changing one byte of a host setup marks it changed", "[simulation][unit]")
{
    run_files run = pinned_run();
    const std::uint64_t pinned = *run.scenario_file.parsed.value->hosts[0].setup.hash;
    run.hosts[0].setup.text.back() = ' '; // the final newline becomes a space
    const std::uint64_t actual = content_hash(run.hosts[0].setup.text);

    const std::vector<pin_status> pins = check_pins(run);
    const pin_status& host = pin(pins, "hosts[0].hash");
    CHECK(host.state == pin_state::changed);
    CHECK(host.pinned == pinned);
    CHECK(host.actual == actual);
    CHECK(host.file == "host.yaml");
    CHECK(has_changed_pins(pins));

    // The other pins still match
    CHECK(pin(pins, "world.hash").state == pin_state::matches);
    CHECK(pin(pins, "host-a.vehicle.contact_mesh.hash").state == pin_state::matches);
}

TEST_CASE("run file hash: a changed mesh, an unpinned file and an unread one", "[simulation][unit]")
{
    const std::string host = host_text(content_hash_text(contact_mesh), "0000000000000000");
    std::string scenario = scenario_text(content_hash_text(world_text), content_hash_text(host));
    scenario.replace(scenario.find(", hash: " + content_hash_text(world_text)), 8 + 16, "");
    run_files run = make_run(scenario, host);
    run.hosts[0].contact_mesh.read = false;
    run.hosts[0].contact_mesh.bytes.clear();

    const std::vector<pin_status> pins = check_pins(run);
    CHECK(pin(pins, "world.hash").state == pin_state::unpinned);
    CHECK_FALSE(pin(pins, "world.hash").pinned.has_value());
    CHECK(pin(pins, "world.hash").actual == content_hash(world_text));
    CHECK(pin(pins, "hosts[0].hash").state == pin_state::matches);
    CHECK(pin(pins, "host-a.vehicle.contact_mesh.hash").state == pin_state::unread);
    CHECK_FALSE(pin(pins, "host-a.vehicle.contact_mesh.hash").actual.has_value());
    CHECK(pin(pins, "host-a.vehicle.display_model.hash").state == pin_state::changed);

    CHECK(to_string(pin_state::changed) == "changed");
    CHECK(to_string(pin_state::unpinned) == "unpinned");
}

TEST_CASE("run file hash: accepting pins the new hashes in memory", "[simulation][unit]")
{
    run_files run = pinned_run();
    run.hosts[0].setup.text += "# edited elsewhere\n";
    run.hosts[0].display_model->bytes = bytes_of("a new display model");

    REQUIRE(has_changed_pins(check_pins(run)));
    CHECK(accept_changes(run) == 2);

    const std::vector<pin_status> pins = check_pins(run);
    CHECK_FALSE(has_changed_pins(pins));
    for (const pin_status& p : pins)
    {
        INFO(p.path);
        CHECK(p.state == pin_state::matches);
    }

    // The pins the next save writes
    CHECK(run.scenario_file.parsed.value->hosts[0].setup.hash == content_hash(run.hosts[0].setup.text));
    CHECK(run.hosts[0].setup.parsed.value->vehicle.display_model->hash == content_hash("a new display model"));

    // Nothing left to accept; an unread file isn't pinned
    CHECK(accept_changes(run) == 0);
    run.hosts[0].contact_mesh.read = false;
    CHECK(accept_changes(run) == 0);
}

TEST_CASE("run file hash: a run whose scenario didn't parse has no pins", "[simulation][unit]")
{
    run_files run;
    run.scenario_file.parsed = parse_scenario("not: a scenario\n", "s.avis.yaml");
    REQUIRE_FALSE(run.scenario_file.parsed.ok());
    CHECK(check_pins(run).empty());
    CHECK(accept_changes(run) == 0);
}
