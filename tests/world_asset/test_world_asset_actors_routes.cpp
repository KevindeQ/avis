// The world asset pack's actors and routes, actors.bin and routes.yaml (docs/tasks/16-geo-and-world-assets.md §16.7):
// the fixture's actors, routes and spawns read back; pose_at returns a sample exactly at its time and the
// interpolated pose between samples; route_point_at gives the first point at 0 and the last at the route's length;
// the run-frame conversions carry poses through anchor_to_run; the readers refuse what doesn't fit.

#include "helpers/temporary_directory.h"
#include "world_asset/world_asset_test_support.h"

#include "avis/geo/frames.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/manifest.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace
{
    namespace fixture = avis::tests::world_asset;
    using avis::world_asset::world_asset_error_kind;
    using Catch::Matchers::ContainsSubstring;
    using Catch::Matchers::WithinAbs;

    constexpr std::int64_t second = 1'000'000'000;

    avis::world_asset::world_asset_pack open_fixture()
    {
        auto pack = avis::world_asset::world_asset_pack::open(fixture::fixture_directory());
        REQUIRE(pack);
        return std::move(*pack);
    }

    avis::world_asset::manifest small_manifest()
    {
        auto manifest = avis::world_asset::parse_manifest(fixture::small_manifest());
        REQUIRE(manifest);
        return std::move(*manifest);
    }

    Eigen::Quaterniond yaw(const double radians)
    {
        return Eigen::Quaterniond{ Eigen::AngleAxisd{ radians, Eigen::Vector3d::UnitZ() } };
    }

    double angle_between(const Eigen::Quaterniond& first, const Eigen::Quaterniond& second)
    {
        return first.angularDistance(second);
    }

    void check_same(const avis::geo::rigid_transform& actual, const avis::geo::rigid_transform& expected)
    {
        CHECK(actual.translation == expected.translation);
        CHECK(actual.rotation.coeffs() == expected.rotation.coeffs());
    }

    void check_near(
        const avis::geo::rigid_transform& actual,
        const avis::geo::rigid_transform& expected,
        const double metres = 1e-9,
        const double radians = 1e-9)
    {
        CHECK((actual.translation - expected.translation).norm() < metres);
        CHECK(angle_between(actual.rotation, expected.rotation) < radians);
    }

    // --- actors.bin from its parts, following 04a appendix D on its own ---

    struct written_box
    {
        std::uint32_t track = 0;
        std::uint8_t actor_class = 40; // car
        std::array<float, 3> extent{ 4.0F, 2.0F, 1.5F };
        std::uint64_t anchor = 0;
        float height_offset = 0.0F;
        std::uint8_t flags = 0;
    };

    struct written_recorded : written_box
    {
        std::uint64_t first_sample = 0;
        std::uint32_t sample_count = 0;
    };

    struct written_stationary : written_box
    {
        std::array<double, 3> position{};
        std::array<double, 4> orientation{ 1.0, 0.0, 0.0, 0.0 };
        std::uint16_t source_drive = 0;
    };

    struct written_sample
    {
        std::int64_t time_ns = 0;
        std::array<double, 3> position{};
        std::array<double, 4> orientation{ 1.0, 0.0, 0.0, 0.0 };
    };

    struct actors_writer
    {
        std::array<char, 4> magic{ 'A', 'V', 'W', 'A' };
        std::uint16_t major = 1;
        std::uint16_t minor = 0;
        std::uint32_t header_size = 48;
        std::uint32_t recorded_size = 48;
        std::uint32_t stationary_size = 96;
        std::uint32_t sample_size = 64;
        std::vector<written_recorded> recorded;
        std::vector<written_stationary> stationary;
        std::vector<written_sample> samples;
        std::uint64_t samples_offset = 0; // 0: right after the actors
        std::uint64_t sample_count_override = std::numeric_limits<std::uint64_t>::max(); // max: samples.size()

        std::vector<std::byte> bytes() const
        {
            std::vector<std::byte> out;
            const auto put = [&](const auto value)
            {
                const std::size_t at = out.size();
                out.resize(at + sizeof(value));
                std::memcpy(out.data() + at, &value, sizeof(value));
            };
            const std::uint64_t table = samples_offset != 0 ?
                                            samples_offset :
                                            header_size + std::uint64_t{ recorded_size } * recorded.size() +
                                                std::uint64_t{ stationary_size } * stationary.size();
            for (const char c : magic)
            {
                put(c);
            }
            put(major);
            put(minor);
            put(header_size);
            put(recorded_size);
            put(stationary_size);
            put(sample_size);
            put(static_cast<std::uint32_t>(recorded.size()));
            put(static_cast<std::uint32_t>(stationary.size()));
            put(sample_count_override != std::numeric_limits<std::uint64_t>::max() ? sample_count_override :
                                                                                     std::uint64_t{ samples.size() });
            put(table);
            out.resize(header_size);
            for (const written_recorded& actor : recorded)
            {
                const std::size_t start = out.size();
                put(actor.anchor);
                put(actor.first_sample);
                for (const float v : actor.extent)
                {
                    put(v);
                }
                put(actor.height_offset);
                put(actor.track);
                put(actor.sample_count);
                put(actor.actor_class);
                put(actor.flags);
                out.resize(start + recorded_size);
            }
            for (const written_stationary& actor : stationary)
            {
                const std::size_t start = out.size();
                put(actor.anchor);
                for (const double v : actor.position)
                {
                    put(v);
                }
                for (const double v : actor.orientation)
                {
                    put(v);
                }
                for (const float v : actor.extent)
                {
                    put(v);
                }
                put(actor.height_offset);
                put(actor.track);
                put(actor.source_drive);
                put(actor.actor_class);
                put(actor.flags);
                out.resize(start + stationary_size);
            }
            out.resize(static_cast<std::size_t>(table));
            for (const written_sample& sample : samples)
            {
                const std::size_t start = out.size();
                put(sample.time_ns);
                for (const double v : sample.position)
                {
                    put(v);
                }
                for (const double v : sample.orientation)
                {
                    put(v);
                }
                out.resize(start + sample_size);
            }
            return out;
        }
    };

    // Two recorded actors (tracks 1 and 2, two samples each) and one stationary actor, in anchor P
    actors_writer valid_actors()
    {
        const std::uint64_t anchor = fixture::fixture_anchor_p().value();
        actors_writer writer;
        written_recorded first;
        first.track = 1;
        first.anchor = anchor;
        first.first_sample = 0;
        first.sample_count = 2;
        written_recorded second_actor = first;
        second_actor.track = 2;
        second_actor.first_sample = 2;
        second_actor.actor_class = 48; // person
        writer.recorded = { first, second_actor };
        writer.samples = {
            { .time_ns = 0, .position = { 0.0, 0.0, 0.0 } },
            { .time_ns = second, .position = { 1.0, 0.0, 0.0 } },
            { .time_ns = 0, .position = { 0.0, 5.0, 0.0 } },
            { .time_ns = 2 * second, .position = { 0.0, 6.0, 0.0 } },
        };
        written_stationary parked;
        parked.track = 9;
        parked.anchor = anchor;
        parked.position = { 3.0, 4.0, 0.5 };
        writer.stationary = { parked };
        return writer;
    }

    std::string replaced(std::string text, const std::string_view from, const std::string_view to)
    {
        const std::size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
        return text;
    }

    void write_text(const std::filesystem::path& path, const std::string_view text)
    {
        avis::tests::write_file(path, std::as_bytes(std::span{ text.data(), text.size() }));
    }

    // A small routes file in anchor P: one route of three points and two spawns
    std::string small_routes()
    {
        return R"(format_version: { major: 1, minor: 0 }
routes:
  - name: loop
    anchor: "16/34297/22504"
    points: [[0.0, 0.0, 0.0], [3.0, 4.0, 0.0], [3.0, 4.0, 12.0]]
    speed_hints_mps: [1.0, 2.0, 3.0]
    timed:
      - { time_ns: 0, position: [0.0, 0.0, 0.0], orientation: [1.0, 0.0, 0.0, 0.0] }
      - { time_ns: 5, position: [3.0, 4.0, 0.0], orientation: [1.0, 0.0, 0.0, 0.0] }
spawns:
  - { name: on_loop, on_route: loop, at_m: 17.0 }
  - { name: placed, anchor: "16/34297/22504", position: [1.0, 2.0, 3.0], orientation: [0.0, 0.0, 0.0, 1.0] }
)";
    }
} // namespace

TEST_CASE("world_asset actors: the fixture's actors read back", "[world_asset]")
{
    using namespace avis::world_asset;
    const world_asset_pack pack = open_fixture();
    const avis::result<actor_set> actors = pack.read_actors();
    REQUIRE(actors);
    CHECK(actors->format_version == format_version{ 1, 0 });

    // Recorded: sorted by track id
    REQUIRE(actors->recorded.size() == 2);
    const recorded_actor& person = actors->recorded[0];
    const recorded_actor& car = actors->recorded[1];
    CHECK(person.track_id == 3);
    CHECK(person.actor_class == 48);
    CHECK(person.extent == Eigen::Vector3f{ 0.6F, 0.6F, 1.8F });
    CHECK(person.anchor == fixture::fixture_anchor_q());
    CHECK(person.height_offset_m == 0.15F);
    CHECK(person.height_offset_large);
    REQUIRE(person.track.size() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        INFO(i);
        CHECK(person.track[i].time_ns == 2 * second + static_cast<std::int64_t>(i) * second / 2);
        CHECK(
            person.track[i].pose.translation == Eigen::Vector3d{ -190.0, 10.0 + 0.7 * static_cast<double>(i), 116.05 });
        CHECK(angle_between(person.track[i].pose.rotation, yaw(std::numbers::pi / 2)) < 1e-12);
    }

    CHECK(car.track_id == 7);
    CHECK(car.actor_class == 40);
    CHECK(car.anchor == fixture::fixture_anchor_p());
    CHECK(car.height_offset_m == 0.02F);
    CHECK_FALSE(car.height_offset_large);
    REQUIRE(car.track.size() == 5);
    CHECK(car.track.front().time_ns == second);
    CHECK(car.track.back().time_ns == 3 * second);
    CHECK(car.track[2].pose.translation == Eigen::Vector3d{ -10.0, 13.0, 115.8 });
    CHECK(angle_between(car.track[4].pose.rotation, yaw(0.4)) < 1e-12);

    CHECK(actors->find_recorded(7) == &car);
    CHECK(actors->find_recorded(3) == &person);
    CHECK(actors->find_recorded(5) == nullptr); // stationary, not recorded

    // Stationary: sorted by (track id, drive); track 12 once per drive
    REQUIRE(actors->stationary.size() == 3);
    const stationary_actor& van = actors->stationary[0];
    CHECK(van.track_id == 5);
    CHECK(van.actor_class == 43);
    CHECK(van.anchor == fixture::fixture_anchor_q());
    CHECK(van.source_drive == 0);
    CHECK(van.pose.translation == Eigen::Vector3d{ -180.0, 20.0, 116.2 });
    CHECK(angle_between(van.pose.rotation, yaw(-std::numbers::pi / 6)) < 1e-12);
    CHECK(van.height_offset_m == -0.03F);
    CHECK_FALSE(van.height_offset_large);
    CHECK(actors->stationary[1].track_id == 12);
    CHECK(actors->stationary[1].source_drive == 0);
    CHECK_FALSE(actors->stationary[1].height_offset_large);
    CHECK(actors->stationary[2].track_id == 12);
    CHECK(actors->stationary[2].source_drive == 1);
    CHECK(actors->stationary[2].height_offset_large); // 12 cm, on filled road
    CHECK(actors->stationary[2].extent == Eigen::Vector3f{ 4.5F, 1.8F, 1.45F });
}

TEST_CASE("world_asset actors: pose_at interpolates a track", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<actor_set> actors = open_fixture().read_actors();
    REQUIRE(actors);
    const recorded_actor& car = *actors->find_recorded(7);

    SECTION("a sample's time gives the sample exactly")
    {
        for (const track_sample& sample : car.track)
        {
            const auto pose = pose_at(car, sample.time_ns);
            REQUIRE(pose);
            check_same(*pose, sample.pose);
        }
    }
    SECTION("halfway and a quarter of the way between two samples")
    {
        // Samples 1 and 2: (-15, 12.25) at yaw 0.1 and (-10, 13) at yaw 0.2, half a second apart
        const auto halfway = pose_at(car, car.track[1].time_ns + second / 4);
        REQUIRE(halfway);
        check_near(*halfway, { .translation = { -12.5, 12.625, 115.8 }, .rotation = yaw(0.15) }, 1e-12, 1e-12);
        const auto quarter = pose_at(car.track, car.track[1].time_ns + second / 8);
        REQUIRE(quarter);
        check_near(*quarter, { .translation = { -13.75, 12.4375, 115.8 }, .rotation = yaw(0.125) }, 1e-12, 1e-12);
        CHECK(std::abs(quarter->rotation.norm() - 1.0) < 1e-15);
    }
    SECTION("before the first sample and after the last, the actor doesn't exist")
    {
        CHECK_FALSE(pose_at(car, car.track.front().time_ns - 1).has_value());
        CHECK_FALSE(pose_at(car, car.track.back().time_ns + 1).has_value());
        CHECK_FALSE(pose_at(std::span<const track_sample>{}, 0).has_value());
    }
    SECTION("one sample, and the shorter way round")
    {
        const std::vector<track_sample> one{ { .time_ns = 10, .pose = { .translation = { 1.0, 2.0, 3.0 } } } };
        REQUIRE(pose_at(one, 10));
        CHECK(pose_at(one, 10)->translation == Eigen::Vector3d{ 1.0, 2.0, 3.0 });
        CHECK_FALSE(pose_at(one, 9).has_value());
        CHECK_FALSE(pose_at(one, 11).has_value());

        // From yaw +170° to −170° (q and a negated q): through 180°, not through 0°
        Eigen::Quaterniond end = yaw(-170.0 * std::numbers::pi / 180.0);
        end.coeffs() = -end.coeffs();
        const std::vector<track_sample> turn{
            { .time_ns = 0, .pose = { .rotation = yaw(170.0 * std::numbers::pi / 180.0) } },
            { .time_ns = 2, .pose = { .rotation = end } },
        };
        const auto middle = pose_at(turn, 1);
        REQUIRE(middle);
        CHECK(angle_between(middle->rotation, yaw(std::numbers::pi)) < 1e-12);
    }
}

TEST_CASE("world_asset actors: actors in the run frame", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<actor_set> actors = open_fixture().read_actors();
    REQUIRE(actors);
    const auto frame_p = avis::geo::make_run_frame(fixture::fixture_anchor_p());
    const auto frame_q = avis::geo::make_run_frame(fixture::fixture_anchor_q());
    REQUIRE(frame_p);
    REQUIRE(frame_q);

    const recorded_actor& person = actors->recorded[0]; // in Q
    const recorded_actor in_p = to_run_frame(person, *frame_p);
    CHECK(in_p.anchor == fixture::fixture_anchor_p());
    REQUIRE(in_p.track.size() == person.track.size());
    const avis::geo::rigid_transform q_to_p = avis::geo::anchor_to_run(person.anchor, frame_p->anchor);
    for (std::size_t i = 0; i < person.track.size(); ++i)
    {
        INFO(i);
        CHECK(in_p.track[i].time_ns == person.track[i].time_ns);
        check_near(in_p.track[i].pose, q_to_p * person.track[i].pose);
        // Q lies east of P: about one anchor cell (≈ 400 m) further east
        CHECK(in_p.track[i].pose.translation.x() - person.track[i].pose.translation.x() > 350.0);
    }
    // The box and its other fields don't change
    CHECK(in_p.extent == person.extent);
    CHECK(in_p.track_id == person.track_id);

    // Already in that frame: unchanged, bit for bit
    const recorded_actor in_q = to_run_frame(person, *frame_q);
    for (std::size_t i = 0; i < person.track.size(); ++i)
    {
        check_same(in_q.track[i].pose, person.track[i].pose);
    }

    const stationary_actor& van = actors->stationary[0]; // in Q
    const stationary_actor van_in_p = to_run_frame(van, *frame_p);
    CHECK(van_in_p.anchor == fixture::fixture_anchor_p());
    check_near(van_in_p.pose, q_to_p * van.pose);
    check_same(to_run_frame(van, *frame_q).pose, van.pose);

    // Round trip back to Q within 0.1 mm
    check_near(to_run_frame(to_run_frame(van, *frame_p), *frame_q).pose, van.pose, 1e-4, 1e-9);
}

TEST_CASE("world_asset actors: actors.bin refusals and a newer minor version", "[world_asset][unit]")
{
    using namespace avis::world_asset;
    const manifest m = small_manifest();

    SECTION("the valid writer reads")
    {
        const avis::result<actor_set> actors = read_actors(valid_actors().bytes(), m);
        REQUIRE(actors);
        REQUIRE(actors->recorded.size() == 2);
        CHECK(actors->recorded[1].actor_class == 48);
        CHECK(actors->recorded[1].track[1].pose.translation == Eigen::Vector3d{ 0.0, 6.0, 0.0 });
        REQUIRE(actors->stationary.size() == 1);
        CHECK(actors->stationary[0].pose.translation == Eigen::Vector3d{ 3.0, 4.0, 0.5 });
    }
    SECTION("an empty file of a pack without actors")
    {
        actors_writer writer;
        const avis::result<actor_set> actors = read_actors(writer.bytes(), m);
        REQUIRE(actors);
        CHECK(actors->recorded.empty());
        CHECK(actors->stationary.empty());
    }
    SECTION("a newer minor version with longer records and a reserved flag bit set")
    {
        actors_writer writer = valid_actors();
        writer.minor = 3;
        writer.header_size = 64;
        writer.recorded_size = 56;
        writer.stationary_size = 104;
        writer.sample_size = 72;
        writer.recorded[0].flags = 0x81; // the height-offset flag, and a reserved bit
        writer.samples_offset = 64 + 2 * 56 + 104 + 16; // with a gap after the actors
        const avis::result<actor_set> actors = read_actors(writer.bytes(), m);
        REQUIRE(actors);
        CHECK(actors->format_version == format_version{ 1, 3 });
        CHECK(actors->recorded[0].height_offset_large);
        CHECK(actors->recorded[1].track[0].pose.translation == Eigen::Vector3d{ 0.0, 5.0, 0.0 });
        CHECK(actors->stationary[0].pose.translation == Eigen::Vector3d{ 3.0, 4.0, 0.5 });
    }
    SECTION("another major version")
    {
        actors_writer writer = valid_actors();
        writer.major = 2;
        const avis::result<actor_set> actors = read_actors(writer.bytes(), m, "a.bin");
        REQUIRE_FALSE(actors);
        CHECK(is_error(actors.error(), world_asset_error_kind::unsupported_format_version));
        CHECK_THAT(actors.error().message, ContainsSubstring("format version 2.0"));
    }

    struct bad_case
    {
        std::string_view what;
        actors_writer writer;
        std::string_view message;
    };
    std::vector<bad_case> cases;
    const auto add = [&](const std::string_view what, const std::string_view message, auto change)
    {
        actors_writer writer = valid_actors();
        change(writer);
        cases.push_back({ what, std::move(writer), message });
    };
    add("the magic", "doesn't start with \"AVWA\"", [](actors_writer& w) { w.magic = { 'A', 'V', 'W', 'I' }; });
    add("a short header", "smaller than", [](actors_writer& w) { w.header_size = 40; });
    add("a short sample", "smaller than", [](actors_writer& w) { w.sample_size = 56; });
    add("an unaligned size", "multiples of 8", [](actors_writer& w) { w.stationary_size = 100; });
    add("a sample table inside the actors", "isn't 8-byte aligned", [](actors_writer& w) { w.samples_offset = 48; });
    add("an unaligned sample table",
        "isn't 8-byte aligned",
        [](actors_writer& w) { w.samples_offset = 48 + 2 * 48 + 96 + 4; });
    add("more samples than the file has", "runs past", [](actors_writer& w) { w.sample_count_override = 1'000'000; });
    add("tracks out of order",
        "doesn't follow track",
        [](actors_writer& w)
        {
            w.recorded[0].track = 2;
            w.recorded[1].track = 1;
        });
    add("a track twice", "doesn't follow track", [](actors_writer& w) { w.recorded[1].track = 1; });
    add("no samples",
        "samples",
        [](actors_writer& w)
        {
            w.recorded[0].sample_count = 0;
            w.recorded[1].first_sample = 0;
        });
    add("a gap between ranges", "aren't the next", [](actors_writer& w) { w.recorded[1].first_sample = 3; });
    add("an unused sample", "use 3 of the 4 samples", [](actors_writer& w) { w.recorded[1].sample_count = 1; });
    add("a range past the table", "aren't the next", [](actors_writer& w) { w.recorded[1].sample_count = 3; });
    add("a class the table doesn't have",
        "class 255 isn't in the class table",
        [](actors_writer& w) { w.recorded[0].actor_class = 255; });
    add("an anchor at level 17",
        "isn't a level-16 cell",
        [](actors_writer& w) { w.recorded[0].anchor = fixture::fixture_tile_a().ancestor(17).value(); });
    add("an anchor that isn't a cell id",
        "isn't a level-16 cell",
        [](actors_writer& w) { w.stationary[0].anchor = ~std::uint64_t{ 0 }; });
    add("a zero extent", "isn't positive", [](actors_writer& w) { w.recorded[1].extent[2] = 0.0F; });
    add("a non-finite height offset",
        "height offset isn't finite",
        [](actors_writer& w) { w.stationary[0].height_offset = std::numeric_limits<float>::quiet_NaN(); });
    add("a source drive the manifest doesn't list",
        "source drive 1 isn't one of the manifest's 1 drives",
        [](actors_writer& w) { w.stationary[0].source_drive = 1; });
    add("a stationary actor twice",
        "doesn't follow track 9 of drive 0",
        [](actors_writer& w) { w.stationary.push_back(w.stationary[0]); });
    add("a rotation that isn't a unit quaternion",
        "isn't 1",
        [](actors_writer& w) { w.samples[1].orientation = { 1.0, 0.01, 0.0, 0.0 }; });
    add("a stationary rotation that isn't a unit quaternion",
        "isn't 1",
        [](actors_writer& w) { w.stationary[0].orientation = { 0.0, 0.0, 0.0, 0.0 }; });
    add("a position that isn't finite",
        "isn't finite",
        [](actors_writer& w) { w.samples[2].position[0] = std::numeric_limits<double>::infinity(); });
    add("a time that doesn't increase", "doesn't come after", [](actors_writer& w) { w.samples[3].time_ns = 0; });

    for (const bad_case& bad : cases)
    {
        INFO(bad.what);
        const avis::result<actor_set> actors = read_actors(bad.writer.bytes(), m, "a.bin");
        REQUIRE_FALSE(actors);
        CHECK(is_error(actors.error(), world_asset_error_kind::actors_invalid));
        CHECK_THAT(actors.error().message, Catch::Matchers::StartsWith("a.bin: "));
        CHECK_THAT(actors.error().message, ContainsSubstring(std::string{ bad.message }));
    }

    SECTION("a truncated file")
    {
        std::vector<std::byte> bytes = valid_actors().bytes();
        for (const std::size_t size : { std::size_t{ 0 }, std::size_t{ 47 }, std::size_t{ 100 }, bytes.size() - 1 })
        {
            INFO(size);
            const avis::result<actor_set> actors = read_actors(std::span{ bytes.data(), size }, m);
            REQUIRE_FALSE(actors);
            CHECK(is_error(actors.error(), world_asset_error_kind::actors_invalid));
        }
    }
}

TEST_CASE("world_asset routes: the fixture's routes and spawns read back", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<route_set> routes = open_fixture().read_routes();
    REQUIRE(routes);
    CHECK(routes->format_version == format_version{ 1, 0 });

    // Sorted by name
    REQUIRE(routes->routes.size() == 2);
    const route& detour = routes->routes[0];
    const route& drive = routes->routes[1];
    CHECK(detour.name == "detour");
    CHECK(drive.name == recorded_drive_route);
    CHECK(routes->find_route("recorded_drive") == &drive);
    CHECK(routes->find_route("detour") == &detour);
    CHECK(routes->find_route("nowhere") == nullptr);

    CHECK(drive.anchor == fixture::fixture_anchor_p());
    CHECK(
        drive.points == std::vector<Eigen::Vector3d>{ { -30.0, 12.0, 115.6 },
                                                      { -20.0, 12.0, 115.6 },
                                                      { -10.0, 13.0, 115.6 },
                                                      { 0.0, 15.0, 115.7 },
                                                      { 10.0, 18.0, 115.7 } });
    CHECK(drive.speed_hints_mps == std::vector{ 8.0, 9.0, 10.0, 10.0, 8.5 });
    REQUIRE(drive.has_timing());
    REQUIRE(drive.timed.size() == 5);
    for (std::size_t i = 0; i < drive.timed.size(); ++i)
    {
        INFO(i);
        CHECK(drive.timed[i].time_ns == static_cast<std::int64_t>(i) * second);
        CHECK(drive.timed[i].pose.translation == drive.points[i]);
    }
    CHECK(drive.timed[0].pose.rotation.coeffs() == Eigen::Quaterniond::Identity().coeffs());
    CHECK(angle_between(drive.timed[1].pose.rotation, yaw(std::atan2(1.0, 10.0))) < 1e-12);

    CHECK(detour.anchor == fixture::fixture_anchor_q());
    CHECK(detour.points.size() == 3);
    CHECK(detour.speed_hints_mps.empty());
    CHECK_FALSE(detour.has_timing());

    REQUIRE(routes->spawns.size() == 3);
    const spawn& junction = routes->spawns[0];
    const spawn& middle = routes->spawns[1];
    const spawn& start = routes->spawns[2];
    CHECK(junction.name == "junction");
    CHECK(middle.name == "middle");
    CHECK(start.name == "start");
    CHECK(routes->find_spawn("start") == &start);
    CHECK(routes->find_spawn("end") == nullptr);

    const auto* const placed = std::get_if<spawn_pose>(&junction.where);
    REQUIRE(placed != nullptr);
    CHECK(placed->anchor == fixture::fixture_anchor_q());
    CHECK(placed->pose.translation == Eigen::Vector3d{ -185.0, 10.0, 116.0 });
    CHECK(angle_between(placed->pose.rotation, yaw(std::numbers::pi / 2)) < 1e-12);
    CHECK_FALSE(junction.speed_mps.has_value());

    const auto* const along = std::get_if<spawn_on_route>(&middle.where);
    REQUIRE(along != nullptr);
    CHECK(along->route == "recorded_drive");
    CHECK(along->at_m == 25.0);
    CHECK(middle.speed_mps == 6.5);
    CHECK(std::get<spawn_on_route>(start.where).at_m == 0.0);
}

TEST_CASE("world_asset routes: route_point_at walks a route", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<route_set> routes = open_fixture().read_routes();
    REQUIRE(routes);
    const route& drive = *routes->find_route("recorded_drive");

    const double length = route_length(drive);
    CHECK_THAT(length, WithinAbs(10.0 + std::sqrt(101.0) + std::sqrt(104.01) + std::sqrt(109.0), 1e-9));

    SECTION("0 is the first point and the length the last, exactly")
    {
        const route_point first = route_point_at(drive, 0.0);
        CHECK(first.position == drive.points.front());
        CHECK(first.segment == 0);
        CHECK(first.tangent == Eigen::Vector3d::UnitX());
        CHECK(first.speed_hint_mps == 8.0);

        const route_point last = route_point_at(drive, length);
        CHECK(last.position == drive.points.back());
        CHECK(last.segment == 3);
        CHECK_THAT(last.tangent.norm(), WithinAbs(1.0, 1e-15));
        CHECK((last.tangent - Eigen::Vector3d{ 10.0, 3.0, 0.0 }.normalized()).norm() < 1e-15);
        CHECK(last.speed_hint_mps == 8.5);
    }
    SECTION("beyond either end, clamped")
    {
        CHECK(route_point_at(drive, -5.0).position == drive.points.front());
        CHECK(route_point_at(drive, length + 100.0).position == drive.points.back());
        CHECK(route_point_at(drive, std::numeric_limits<double>::infinity()).position == drive.points.back());
    }
    SECTION("inside a segment, and on a vertex")
    {
        const route_point inside = route_point_at(drive, 2.5);
        CHECK((inside.position - Eigen::Vector3d{ -27.5, 12.0, 115.6 }).norm() < 1e-12);
        CHECK(inside.segment == 0);
        REQUIRE(inside.speed_hint_mps);
        CHECK_THAT(*inside.speed_hint_mps, WithinAbs(8.25, 1e-12));

        // The vertex between the first two segments is on the second, with its tangent
        const route_point vertex = route_point_at(drive, 10.0);
        CHECK(vertex.segment == 1);
        CHECK(vertex.position == drive.points[1]);
        CHECK((vertex.tangent - Eigen::Vector3d{ 10.0, 1.0, 0.0 }.normalized()).norm() < 1e-15);
        CHECK(vertex.speed_hint_mps == 9.0);

        // The middle spawn, 25 m along: on the third segment
        const route_point spawn = route_point_at(drive, 25.0);
        CHECK(spawn.segment == 2);
        const double into = 25.0 - 10.0 - std::sqrt(101.0);
        const Eigen::Vector3d expected = drive.points[2] + into * (drive.points[3] - drive.points[2]).normalized();
        CHECK((spawn.position - expected).norm() < 1e-12);

        // Without speed hints there's no hint
        CHECK_FALSE(route_point_at(*routes->find_route("detour"), 3.0).speed_hint_mps.has_value());
    }
    SECTION("a route in memory: distances along a vertical segment")
    {
        const route up{
            .name = "up",
            .anchor = fixture::fixture_anchor_p(),
            .points = { { 0.0, 0.0, 0.0 }, { 3.0, 4.0, 0.0 }, { 3.0, 4.0, 12.0 } },
        };
        CHECK(route_length(up) == 17.0);
        const route_point point = route_point_at(up, 11.0);
        CHECK(point.position == Eigen::Vector3d{ 3.0, 4.0, 6.0 });
        CHECK(point.tangent == Eigen::Vector3d::UnitZ());
        CHECK(route_point_at(up, 17.0).position == up.points.back());
    }
}

TEST_CASE("world_asset routes: routes and spawns in the run frame", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<route_set> routes = open_fixture().read_routes();
    REQUIRE(routes);
    const auto frame_p = avis::geo::make_run_frame(fixture::fixture_anchor_p());
    const auto frame_q = avis::geo::make_run_frame(fixture::fixture_anchor_q());
    REQUIRE(frame_p);
    REQUIRE(frame_q);

    const route& drive = *routes->find_route("recorded_drive"); // in P
    const avis::geo::rigid_transform p_to_q = avis::geo::anchor_to_run(drive.anchor, frame_q->anchor);
    const route in_q = to_run_frame(drive, *frame_q);
    CHECK(in_q.anchor == fixture::fixture_anchor_q());
    CHECK(in_q.name == drive.name);
    CHECK(in_q.speed_hints_mps == drive.speed_hints_mps);
    REQUIRE(in_q.points.size() == drive.points.size());
    for (std::size_t i = 0; i < drive.points.size(); ++i)
    {
        CHECK((in_q.points[i] - p_to_q.apply(drive.points[i])).norm() < 1e-9);
    }
    REQUIRE(in_q.timed.size() == drive.timed.size());
    for (std::size_t i = 0; i < drive.timed.size(); ++i)
    {
        check_near(in_q.timed[i].pose, p_to_q * drive.timed[i].pose);
    }
    // A rigid transform keeps the length within rounding
    CHECK_THAT(route_length(in_q), WithinAbs(route_length(drive), 1e-9));

    // Already in that frame: unchanged
    CHECK(to_run_frame(drive, *frame_p).points == drive.points);

    const spawn& junction = *routes->find_spawn("junction"); // a pose in Q
    const spawn junction_in_p = to_run_frame(junction, *frame_p);
    const auto& moved = std::get<spawn_pose>(junction_in_p.where);
    CHECK(moved.anchor == fixture::fixture_anchor_p());
    check_near(
        moved.pose,
        avis::geo::anchor_to_run(fixture::fixture_anchor_q(), frame_p->anchor) *
            std::get<spawn_pose>(junction.where).pose);

    // A spawn on a route has no frame of its own
    const spawn middle = to_run_frame(*routes->find_spawn("middle"), *frame_q);
    CHECK(std::get<spawn_on_route>(middle.where).at_m == 25.0);
    CHECK(middle.speed_mps == 6.5);
}

TEST_CASE("world_asset routes: routes.yaml refusals and a newer minor version", "[world_asset][unit]")
{
    using namespace avis::world_asset;
    const std::string text = small_routes();
    {
        const avis::result<route_set> routes = parse_routes(text);
        REQUIRE(routes);
        CHECK(routes->routes.size() == 1);
        CHECK(routes->spawns.size() == 2);
        CHECK(std::get<spawn_on_route>(routes->find_spawn("on_loop")->where).at_m == 17.0);
        CHECK(std::get<spawn_pose>(routes->find_spawn("placed")->where).pose.rotation.z() == 1.0);
    }

    SECTION("an empty file of a pack without routes")
    {
        const avis::result<route_set> routes =
            parse_routes("format_version: { major: 1, minor: 0 }\nroutes: []\nspawns: []\n");
        REQUIRE(routes);
        CHECK(routes->routes.empty());
        CHECK(routes->spawns.empty());
    }
    SECTION("a newer minor version with keys this build doesn't know")
    {
        const avis::result<route_set> routes = parse_routes(replaced(
            replaced(text, "minor: 0 }", "minor: 2 }\nlanes: [1, 2]"), "    anchor:", "    width_m: 3.5\n    anchor:"));
        REQUIRE(routes);
        CHECK(routes->format_version == format_version{ 1, 2 });
    }
    SECTION("another major version, even with the rest in a shape this build doesn't know")
    {
        const avis::result<route_set> routes = parse_routes("format_version: { major: 2, minor: 0 }\nroutes: 7\n");
        REQUIRE_FALSE(routes);
        CHECK(is_error(routes.error(), world_asset_error_kind::unsupported_format_version));
        CHECK_THAT(routes.error().message, ContainsSubstring("format version 2.0"));
    }

    struct bad_case
    {
        std::string_view what;
        std::string text;
        std::string_view message;
    };
    const std::vector<bad_case> cases{
        { "not YAML", "routes: [", "isn't valid YAML" },
        { "no routes", replaced(text, "routes:\n", "other:\n"), "routes: is missing" },
        { "no spawns", replaced(text, "spawns:\n", "other_spawns:\n"), "spawns: is missing" },
        { "a route that isn't a mapping",
          replaced(text, "  - name: loop\n", "  - 3\n  - name: loop\n"),
          "routes[0]: isn't a mapping" },
        { "a name with a space", replaced(text, "name: loop", "name: big loop"), "routes[0].name: has characters" },
        { "a route twice",
          replaced(
              text,
              "spawns:\n",
              "  - { name: loop, anchor: \"16/34297/22504\", points: [[0, 0, 0], [1, 0, 0]] }\nspawns:\n"),
          "routes[1].name: 'loop' is listed twice" },
        { "an anchor at level 17",
          replaced(text, "    anchor: \"16/34297/22504\"", "    anchor: \"17/68594/45008\""),
          "routes[0].anchor: '17/68594/45008' is at level 17" },
        { "one point",
          replaced(text, "[[0.0, 0.0, 0.0], [3.0, 4.0, 0.0], [3.0, 4.0, 12.0]]", "[[0.0, 0.0, 0.0]]"),
          "has fewer than two points" },
        { "a point of two numbers",
          replaced(text, "[3.0, 4.0, 12.0]]", "[3.0, 4.0]]"),
          "routes[0].points[2]: has 2 numbers, not 3" },
        { "a point that isn't a number",
          replaced(text, "[3.0, 4.0, 12.0]]", "[3.0, 4.0, high]]"),
          "routes[0].points[2][2]: isn't a finite number" },
        { "an infinite point", replaced(text, "[3.0, 4.0, 12.0]]", "[3.0, 4.0, .inf]]"), "isn't a finite number" },
        { "a repeated point",
          replaced(text, "[3.0, 4.0, 12.0]]", "[3.0, 4.0, 0.0]]"),
          "routes[0].points[2]: is the point before it" },
        { "a hint short", replaced(text, "[1.0, 2.0, 3.0]", "[1.0, 2.0]"), "has 2 hints for 3 points" },
        { "a negative hint", replaced(text, "[1.0, 2.0, 3.0]", "[1.0, -2.0, 3.0]"), "routes[0].speed_hints_mps[1]" },
        { "one timed pose",
          replaced(text, "      - { time_ns: 5, position: [3.0, 4.0, 0.0], orientation: [1.0, 0.0, 0.0, 0.0] }\n", ""),
          "routes[0].timed: has fewer than two poses" },
        { "timed poses out of order",
          replaced(text, "time_ns: 5", "time_ns: 0"),
          "routes[0].timed[1].time_ns: doesn't come after" },
        { "a timed pose without a time", replaced(text, "time_ns: 5, ", ""), "routes[0].timed[1].time_ns: is missing" },
        { "a rotation that isn't unit",
          replaced(
              text,
              "position: [3.0, 4.0, 0.0], orientation: [1.0, 0.0, 0.0, 0.0]",
              "position: [3.0, 4.0, 0.0], orientation: [1.0, 0.0, 0.0, 0.1]"),
          "routes[0].timed[1].orientation: isn't a unit quaternion" },
        { "a rotation of three numbers",
          replaced(text, "orientation: [0.0, 0.0, 0.0, 1.0]", "orientation: [0.0, 0.0, 1.0]"),
          "spawns[1].orientation: has 3 numbers, not 4" },
        { "a spawn on a route the file doesn't have",
          replaced(text, "on_route: loop", "on_route: lap"),
          "spawns[0].on_route: 'lap' isn't a route" },
        { "a spawn past the route's end",
          replaced(text, "at_m: 17.0", "at_m: 17.5"),
          "spawns[0].at_m: 17.5 m is past the end of 'loop', 17 m long" },
        { "a negative distance", replaced(text, "at_m: 17.0", "at_m: -1"), "spawns[0].at_m" },
        { "a spawn without a distance", replaced(text, ", at_m: 17.0", ""), "spawns[0].at_m: is missing" },
        { "a spawn on a route and at a pose",
          replaced(text, "at_m: 17.0", "at_m: 1.0, position: [0, 0, 0]"),
          "spawns[0]: has both on_route and a pose" },
        { "a spawn without a pose's anchor",
          replaced(text, "anchor: \"16/34297/22504\", position", "position"),
          "spawns[1].anchor: is missing" },
        { "a negative speed", replaced(text, "at_m: 17.0", "at_m: 17.0, speed_mps: -1"), "spawns[0].speed_mps" },
        { "a spawn twice",
          replaced(text, "name: placed", "name: on_loop"),
          "spawns[1].name: 'on_loop' is listed twice" },
    };
    for (const bad_case& bad : cases)
    {
        INFO(bad.what);
        const avis::result<route_set> routes = parse_routes(bad.text, "small_routes.yaml");
        REQUIRE_FALSE(routes);
        CHECK(is_error(routes.error(), world_asset_error_kind::routes_invalid));
        CHECK_THAT(routes.error().message, Catch::Matchers::StartsWith("small_routes.yaml:"));
        CHECK_THAT(routes.error().message, ContainsSubstring(std::string{ bad.message }));
    }
}

TEST_CASE("world_asset pack: actors and routes of a pack, and packs without them", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::tests::temporary_directory root;
    const std::filesystem::path directory = fixture::copy_fixture(root.path());

    SECTION("the paths")
    {
        const world_asset_pack pack = open_fixture();
        CHECK(pack.actors_path() == fixture::fixture_directory() / "actors.bin");
        CHECK(pack.routes_path() == fixture::fixture_directory() / "routes.yaml");
    }
    SECTION("no actors.bin, while the manifest lists actors")
    {
        std::filesystem::remove(directory / "actors.bin");
        const auto pack = world_asset_pack::open(directory);
        REQUIRE(pack);
        const avis::result<actor_set> actors = pack->read_actors();
        REQUIRE_FALSE(actors);
        CHECK(is_error(actors.error(), world_asset_error_kind::actors_invalid));
        CHECK_THAT(actors.error().message, ContainsSubstring("has no actors.bin"));
    }
    SECTION("no actors.bin, and no actors in the manifest")
    {
        std::filesystem::remove(directory / "actors.bin");
        const std::vector<std::byte> bytes = avis::tests::read_file(directory / "manifest.yaml");
        write_text(
            directory / "manifest.yaml",
            replaced(
                std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() },
                "recorded_actors, stationary_actors, ",
                ""));
        const auto pack = world_asset_pack::open(directory);
        REQUIRE(pack);
        const avis::result<actor_set> actors = pack->read_actors();
        REQUIRE(actors);
        CHECK(actors->recorded.empty());
        CHECK(actors->stationary.empty());
    }
    SECTION("no routes.yaml")
    {
        std::filesystem::remove(directory / "routes.yaml");
        const auto pack = world_asset_pack::open(directory);
        REQUIRE(pack);
        const avis::result<route_set> routes = pack->read_routes();
        REQUIRE(routes);
        CHECK(routes->routes.empty());
        CHECK(routes->spawns.empty());
    }
    SECTION("a broken routes.yaml names the file")
    {
        write_text(directory / "routes.yaml", "format_version: { major: 1, minor: 0 }\nroutes: {}\nspawns: []\n");
        const auto pack = world_asset_pack::open(directory); // open doesn't read the routes
        REQUIRE(pack);
        const avis::result<route_set> routes = pack->read_routes();
        REQUIRE_FALSE(routes);
        CHECK(is_error(routes.error(), world_asset_error_kind::routes_invalid));
        CHECK_THAT(routes.error().message, ContainsSubstring("routes.yaml:2:"));
        CHECK_THAT(routes.error().message, ContainsSubstring("routes: isn't a list"));
    }
}
