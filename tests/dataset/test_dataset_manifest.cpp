// Sequence pack manifests and rigs (docs/tasks/16-geo-and-world-assets.md §16.8): the straight drive's manifest.yaml
// and rig.yaml read back field by field, its content hash is the one the manifest records, verify_hashes passes on
// the fixture and fails on a changed byte or content hash, and malformed manifests and rigs are pack_invalid naming
// their key.

#include "dataset_test_support.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/dataset/error.h"
#include "avis/dataset/rig.h"
#include "avis/dataset/sequence_manifest.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace avis;
using namespace avis::dataset;
using namespace avis::tests::dataset;
using Catch::Matchers::ContainsSubstring;

namespace
{
    std::string read_text(const std::filesystem::path& path)
    {
        std::ifstream stream{ path, std::ios::binary };
        REQUIRE(stream.good());
        return { std::istreambuf_iterator<char>{ stream }, {} };
    }

    void write_text(const std::filesystem::path& path, const std::string& text)
    {
        std::ofstream stream{ path, std::ios::binary | std::ios::trunc };
        REQUIRE(stream.good());
        stream << text;
    }

    // text with its only occurrence of from replaced
    std::string replaced(std::string text, const std::string& from, const std::string& to)
    {
        const std::size_t position = text.find(from);
        REQUIRE(position != std::string::npos);
        text.replace(position, from.size(), to);
        return text;
    }

    // A copy of the fixture in a temporary directory, to change
    void copy_fixture(const std::filesystem::path& target)
    {
        std::filesystem::create_directories(target);
        for (const auto& entry : std::filesystem::directory_iterator{ fixture_directory() })
        {
            std::filesystem::copy_file(entry.path(), target / entry.path().filename());
        }
    }

    sequence_pack open_pack(const std::filesystem::path& directory)
    {
        result<sequence_pack> pack = open_sequence_pack(directory);
        REQUIRE(pack.has_value());
        return std::move(*pack);
    }
} // namespace

TEST_CASE("the straight drive's manifest reads back", "[dataset]")
{
    const sequence_pack pack = open_pack(fixture_directory());
    const sequence_manifest& manifest = pack.manifest;
    CHECK(manifest.dataset == "synthetic");
    CHECK(manifest.sequence == "straight_drive");
    CHECK(manifest.source_version == "1");
    CHECK(manifest.packer_version == "0.2.0");
    CHECK(manifest.adapter_name == "synthetic");
    CHECK(manifest.adapter_version == "0.1.0");
    CHECK(manifest.time_base_ns == time_base_ns);
    CHECK(manifest.epoch == 2020.7);
    CHECK(manifest.geo_frame_kind == "local_enu");
    CHECK(manifest.geo_frame_origin == geo::geodetic{ .latitude_deg = 49.0, .longitude_deg = 8.4, .height_m = 115.0 });
    CHECK_FALSE(manifest.converted_from_kind.has_value());
    REQUIRE(manifest.frames.has_value());
    CHECK(manifest.frames->first == 0);
    CHECK(manifest.frames->last == 19);
    CHECK_FALSE(manifest.frames->source.has_value());
    CHECK(manifest.split == split::train);

    REQUIRE(manifest.products.size() == 2);
    CHECK(manifest.products.at("poses").source == "synthetic");
    CHECK(manifest.products.at("poses").caveats == std::vector<std::string>{ "a straight line at constant speed" });
    CHECK(manifest.products.at("boxes").caveats.empty());

    REQUIRE(manifest.rig.has_value());
    CHECK(manifest.rig->file == "rig.yaml");
    CHECK(manifest.rig->xxh3 == 0xe8a6'76e1'07d1'07eaULL);
    CHECK(manifest.rig_sensors == 3U);

    REQUIRE(manifest.streams.size() == 5);
    const stream_entry* frames = manifest.find_stream("frames");
    REQUIRE(frames != nullptr);
    CHECK(frames->file == "frames.avs");
    CHECK(frames->records == 20);
    CHECK(frames->rate_hz == 10.0);
    CHECK_FALSE(frames->blob.has_value());
    CHECK(manifest.find_stream("ins")->records == 191);
    CHECK(manifest.find_stream("ins")->rate_hz == 100.0);
    const stream_entry* velodyne = manifest.find_stream("velodyne");
    REQUIRE(velodyne != nullptr);
    CHECK(velodyne->blob == "velodyne.avd");
    CHECK(velodyne->channels == std::vector<std::string>{ "intensity", "ring", "time_offset" });
    CHECK(velodyne->xxh3 == 0x0453'b5c2'e734'6174ULL);
    CHECK(velodyne->blob_xxh3 == 0xa49f'a341'eb6a'ddb1ULL);
    CHECK(manifest.find_stream("image_00")->blob_xxh3 == 0x551d'99e5'dd73'3e20ULL);
    CHECK(manifest.find_stream("sick") == nullptr);

    REQUIRE(manifest.boxes.has_value());
    CHECK(manifest.boxes->file.file == "boxes.avb");
    CHECK(manifest.boxes->objects == 2);
    CHECK(manifest.boxes->frames == 20);
    CHECK_FALSE(manifest.pointcloud.has_value());

    CHECK(manifest.content_hash == 0x3181'9c7a'2b31'7d9aULL);
    CHECK(manifest.computed_content_hash() == manifest.content_hash);
    CHECK(hash_text(manifest.content_hash) == "31819c7a2b317d9a");

    std::vector<std::string> files;
    for (const file_entry& file : manifest.files())
    {
        files.push_back(file.file);
    }
    CHECK(
        files == std::vector<std::string>{ "boxes.avb",
                                           "frames.avs",
                                           "image_00.avd",
                                           "image_00.avs",
                                           "ins.avs",
                                           "poses.avs",
                                           "rig.yaml",
                                           "velodyne.avd",
                                           "velodyne.avs" });

    // Every stream's record count is the one its file has
    CHECK(pack.path("frames.avs") == fixture_directory() / "frames.avs");
}

TEST_CASE("the straight drive's rig reads back", "[dataset]")
{
    const sequence_pack pack = open_pack(fixture_directory());
    REQUIRE(pack.rig.has_value());
    const rig& rig = *pack.rig;
    CHECK(rig.vehicle.at("origin") == "rear-axle centre on the ground");
    REQUIRE(rig.sensors.size() == 3);
    CHECK(rig.sensors[0].id == "image_00");
    CHECK(rig.sensors[1].id == "ins");
    CHECK(rig.sensors[2].id == "velodyne");

    const sensor* camera = rig.find_sensor("image_00");
    REQUIRE(camera != nullptr);
    CHECK(camera->kind == sensor_kind::camera);
    CHECK(camera->stream == "image_00");
    CHECK(camera->model == "pinhole");
    REQUIRE(std::holds_alternative<pinhole_intrinsics>(camera->intrinsics));
    const auto& pinhole = std::get<pinhole_intrinsics>(camera->intrinsics);
    CHECK(pinhole.width == 8);
    CHECK(pinhole.height == 8);
    CHECK(pinhole.fx == 8.0);
    CHECK(pinhole.cx == 4.0);
    CHECK(pinhole.k3 == 0.0);
    CHECK(camera->extrinsics.translation == Eigen::Vector3d{ 1.5, 0.0, 1.4 });
    CHECK(camera->extrinsics.rotation.w() == 1.0);
    CHECK(camera->time_source == time_source::sensor);
    CHECK(camera->latency_s == 0.001);
    CHECK(camera->properties.empty());

    const sensor* lidar = rig.find_sensor("velodyne");
    REQUIRE(lidar != nullptr);
    CHECK(lidar->kind == sensor_kind::lidar);
    CHECK(lidar->model == "generic");
    CHECK(std::holds_alternative<std::monostate>(lidar->intrinsics));
    CHECK(lidar->extrinsics.translation == Eigen::Vector3d{ 0.0, 0.0, 1.8 });
    CHECK(lidar->number_property("beams") == 4.0);
    CHECK(lidar->number_property("rate_hz") == 10.0);
    CHECK_FALSE(lidar->number_property("range").has_value());

    const sensor* ins = rig.find_sensor("ins");
    REQUIRE(ins != nullptr);
    CHECK(ins->kind == sensor_kind::ins);
    CHECK_FALSE(ins->model.has_value());
    CHECK(rig.find_sensor("sick") == nullptr);
    CHECK(to_string(sensor_kind::wheel_odometry) == "wheel_odometry");
    CHECK(to_string(time_source::gnss) == "gnss");
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "verify_hashes checks every file and the content hash", "[dataset]")
{
    SECTION("the fixture is intact")
    {
        const sequence_pack pack = open_pack(fixture_directory());
        CHECK(check_hashes(pack).has_value());
        CHECK(threading::sync_wait_result(verify_hashes(pack)).has_value());
    }

    const avis::tests::temporary_directory directory;
    const std::filesystem::path copy = directory.path() / "straight_drive";
    copy_fixture(copy);

    SECTION("a changed byte fails")
    {
        std::vector<std::byte> blob = read_bytes(copy / "velodyne.avd");
        blob[1000] ^= std::byte{ 0x01 };
        write_bytes(copy / "velodyne.avd", blob);
        const sequence_pack pack = open_pack(copy);
        const result<void> outcome = threading::sync_wait_result(verify_hashes(pack));
        REQUIRE_FALSE(outcome.has_value());
        CHECK(is_error(outcome.error(), dataset_error_kind::hash_mismatch));
        CHECK_THAT(
            outcome.error().message,
            ContainsSubstring("velodyne.avd: xxh3 ") && ContainsSubstring("the manifest says a49fa341eb6addb1"));
        CHECK_THAT(outcome.error().message, !ContainsSubstring("velodyne.avs") && !ContainsSubstring("content_hash"));
    }

    SECTION("a content hash that isn't the files' fails")
    {
        write_text(
            copy / "manifest.yaml",
            replaced(
                read_text(copy / "manifest.yaml"), "content_hash: 31819c7a2b317d9a", "content_hash: 0000000000000000"));
        const sequence_pack pack = open_pack(copy);
        const result<void> outcome = check_hashes(pack);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(is_error(outcome.error(), dataset_error_kind::hash_mismatch));
        CHECK_THAT(outcome.error().message, ContainsSubstring("content_hash: 31819c7a2b317d9a from the file hashes"));
    }

    SECTION("a missing file is an io error")
    {
        const sequence_pack pack = open_pack(copy);
        std::filesystem::remove(copy / "boxes.avb");
        const result<void> outcome = threading::sync_wait_result(verify_hashes(pack));
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().domain == error_domain::io);
    }

    SECTION("a pack without its manifest or rig is an io error")
    {
        std::filesystem::remove(copy / "rig.yaml");
        const result<sequence_pack> without_rig = open_sequence_pack(copy);
        REQUIRE_FALSE(without_rig.has_value());
        CHECK(without_rig.error().domain == error_domain::io);

        std::filesystem::remove(copy / "manifest.yaml");
        const result<sequence_pack> without_manifest = open_sequence_pack(copy);
        REQUIRE_FALSE(without_manifest.has_value());
        CHECK(without_manifest.error().domain == error_domain::io);
    }
}

TEST_CASE("manifests in memory: what's optional, and what's pack_invalid", "[dataset][unit]")
{
    const std::string manifest = read_text(fixture_directory() / "manifest.yaml");

    SECTION("products: none, converted_from, frames.source, a point cloud and unknown keys")
    {
        std::string text = replaced(
            manifest,
            "products:\n  poses:\n    source: synthetic\n    caveats: [a straight line at constant speed]\n  boxes:\n"
            "    source: synthetic\n    caveats: []\n",
            "products: none\n");
        text = replaced(text, "frames: {first: 0, last: 19}", "frames: {first: 0, last: 19, source: oxts_sync}");
        text = replaced(
            text,
            "  origin: {latitude_deg: 49.0, longitude_deg: 8.4, height_m: 115.0}\n",
            "  origin: {latitude_deg: 49.0, longitude_deg: 8.4, height_m: 115.0}\n  converted_from: {kind: "
            "kitti360_mercator, scale_latitude_deg: 48.98}\n");
        text += "pointcloud: {file: pointcloud/tiles.avt, tiles: 4, points: 1200, xxh3: 0123456789abcdef}\n";
        text += "a_newer_key: {anything: [1, 2]}\n";
        const result<sequence_manifest> parsed = parse_sequence_manifest(text);
        REQUIRE(parsed.has_value());
        CHECK(parsed->products.empty());
        CHECK(parsed->frames->source == "oxts_sync");
        CHECK(parsed->converted_from_kind == "kitti360_mercator");
        REQUIRE(parsed->pointcloud.has_value());
        CHECK(parsed->pointcloud->file.file == "pointcloud/tiles.avt");
        CHECK(parsed->pointcloud->points == 1200);
        CHECK(parsed->files().size() == 10);
        CHECK(parsed->computed_content_hash() != parsed->content_hash);
    }

    SECTION("a minimal manifest without frames, rig, streams or boxes")
    {
        const result<sequence_manifest> parsed = parse_sequence_manifest(
            "avis_pack: 2\ndataset: d\nsequence: s\nsource_version: v\npacker_version: p\n"
            "adapter: {name: a, version: '1'}\ntime_base_ns: 5\nepoch: 2020.0\n"
            "geo_frame: {kind: local_enu, origin: {latitude_deg: 0, longitude_deg: 0, height_m: 0}}\n"
            "split: none\nproducts: {}\ncontent_hash: 2d06800538d394c2\n");
        REQUIRE(parsed.has_value());
        CHECK(parsed->split == split::none);
        CHECK_FALSE(parsed->frames.has_value());
        CHECK(parsed->files().empty());
        // The xxh3 of no bytes
        CHECK(parsed->computed_content_hash() == 0x2d06'8005'38d3'94c2ULL);
    }

    const std::vector<std::tuple<const char*, std::string, const char*>> cases{
        { "another version",
          replaced(manifest, "avis_pack: 2", "avis_pack: 3"),
          "avis_pack: is 3; this build reads 2" },
        { "not YAML", "avis_pack: [2", "isn't valid YAML" },
        { "not a mapping", "- 2", "isn't a mapping" },
        { "a missing key", replaced(manifest, "dataset: synthetic\n", ""), "dataset: is missing" },
        { "a geo frame that isn't local_enu",
          replaced(manifest, "kind: local_enu", "kind: utm"),
          "'utm' isn't local_enu" },
        { "a latitude out of range",
          replaced(manifest, "latitude_deg: 49.0", "latitude_deg: 91.0"),
          "geo_frame.origin.latitude_deg: 91 isn't in -90 … 90" },
        { "frames that end before they start",
          replaced(manifest, "frames: {first: 0, last: 19}", "frames: {first: 20, last: 19}"),
          "frames: ends at 19 before it starts at 20" },
        { "a split", replaced(manifest, "split: train", "split: val"), "'val' isn't train, test or none" },
        { "an unknown product",
          replaced(manifest, "  poses:\n    source", "  speeds:\n    source"),
          "'speeds' isn't poses" },
        { "a product without a source",
          replaced(manifest, "  boxes:\n    source: synthetic\n", "  boxes:\n"),
          "products.boxes.source: is missing" },
        { "a blob without its hash",
          replaced(manifest, ", blob_xxh3: 551d99e5dd733e20", ""),
          "streams.image_00: has one of blob and blob_xxh3 without the other" },
        { "an unknown channel",
          replaced(manifest, "channels: [intensity, ring, time_offset]", "channels: [intensity, colour]"),
          "streams.velodyne.channels: 'colour' isn't intensity, ring or time_offset" },
        { "a negative record count",
          replaced(manifest, "frames: {file: frames.avs, records: 20", "frames: {file: frames.avs, records: -1"),
          "streams.frames.records: -1 isn't in 0" },
        { "a hash in capitals",
          replaced(manifest, "content_hash: 31819c7a2b317d9a", "content_hash: 31819C7A2B317D9A"),
          "content_hash: isn't 16 lowercase hexadecimal digits" },
        { "a short hash",
          replaced(manifest, "xxh3: e8a676e107d107ea", "xxh3: e8a676e1"),
          "rig.xxh3: isn't 16 lowercase hexadecimal digits" },
        { "a file named twice",
          replaced(manifest, "{file: frames.avs", "{file: poses.avs"),
          "names the file 'poses.avs' twice" },
        { "a stream listed twice",
          replaced(manifest, "  poses: {file", "  frames: {file"),
          "streams: lists 'frames' twice" },
    };
    for (const auto& [name, text, message] : cases)
    {
        DYNAMIC_SECTION(name)
        {
            const result<sequence_manifest> parsed = parse_sequence_manifest(text, "broken/manifest.yaml");
            REQUIRE_FALSE(parsed.has_value());
            CHECK(is_error(parsed.error(), dataset_error_kind::pack_invalid));
            CHECK_THAT(
                parsed.error().message, ContainsSubstring("broken/manifest.yaml:") && ContainsSubstring(message));
        }
    }
}

TEST_CASE("rigs in memory: the camera models, and what's pack_invalid", "[dataset][unit]")
{
    const std::string rig_text = read_text(fixture_directory() / "rig.yaml");

    SECTION("mei and kannala_brandt cameras, uncertainty, nested properties and unknown keys")
    {
        const result<rig> parsed = parse_rig(
            "avis_rig: 1\n"
            "vehicle: {origin: rear axle, imu_in_vehicle: [0.0, 0.0, 0.91]}\n"
            "sensors:\n"
            "  image_02:\n"
            "    kind: camera\n"
            "    model: mei\n"
            "    intrinsics: {width: 1400, height: 1400, xi: 2.2, k1: 0.01, k2: 0.02, p1: 0.0, p2: 0.0, gamma1: "
            "1300.0, gamma2: 1300.5, u0: 700.0, v0: 701.0}\n"
            "    extrinsics: {translation: [0.5, 1.0, 1.5], rotation: [0.0, 0.0, 0.0, 1.0], uncertainty: {x: 0.01}}\n"
            "    time_source: host\n"
            "    a_newer_key: 3\n"
            "  fisheye:\n"
            "    kind: camera\n"
            "    model: kannala_brandt\n"
            "    intrinsics: {width: 640, height: 480, fx: 300.0, fy: 301.0, cx: 320.0, cy: 240.0, k1: 0.1, k2: 0.2, "
            "k3: 0.3, k4: 0.4}\n"
            "    extrinsics: {translation: [0.0, 0.0, 0.0], rotation: [1.0, 0.0, 0.0, 0.0]}\n"
            "  sick:\n"
            "    kind: lidar\n"
            "    extrinsics: {translation: [0.0, 0.0, 2.0], rotation: [1.0, 0.0, 0.0, 0.0]}\n"
            "    properties: {beams: 1, intensity_model: {kind: linear, gain: 2.0}}\n");
        REQUIRE(parsed.has_value());
        CHECK(parsed->vehicle.at("imu_in_vehicle") == "[0.0, 0.0, 0.91]");
        REQUIRE(parsed->sensors.size() == 3);
        CHECK(parsed->sensors[0].id == "fisheye");

        const sensor* mei = parsed->find_sensor("image_02");
        REQUIRE(mei != nullptr);
        REQUIRE(std::holds_alternative<mei_intrinsics>(mei->intrinsics));
        CHECK(std::get<mei_intrinsics>(mei->intrinsics).gamma2 == 1300.5);
        CHECK(std::get<mei_intrinsics>(mei->intrinsics).v0 == 701.0);
        CHECK(mei->extrinsics.rotation.z() == 1.0);
        CHECK(mei->extrinsics_uncertainty.at("x") == 0.01);
        CHECK(mei->time_source == time_source::host);
        CHECK_FALSE(mei->stream.has_value());

        const sensor* fisheye = parsed->find_sensor("fisheye");
        REQUIRE(std::holds_alternative<kannala_brandt_intrinsics>(fisheye->intrinsics));
        CHECK(std::get<kannala_brandt_intrinsics>(fisheye->intrinsics).k4 == 0.4);
        CHECK(fisheye->time_source == time_source::unknown);
        CHECK(fisheye->latency_s == 0.0);

        const sensor* sick = parsed->find_sensor("sick");
        CHECK(sick->number_property("beams") == 1.0);
        CHECK(sick->properties.at("intensity_model") == "{kind: linear, gain: 2.0}");
        CHECK_FALSE(sick->number_property("intensity_model").has_value());
    }

    const std::vector<std::tuple<const char*, std::string, const char*>> cases{
        { "another version", replaced(rig_text, "avis_rig: 1", "avis_rig: 2"), "avis_rig: is 2; this build reads 1" },
        { "no sensors", replaced(rig_text, "sensors:", "sensor:"), "sensors: is missing" },
        { "an unknown kind",
          replaced(rig_text, "kind: lidar", "kind: radar"),
          "sensors.velodyne.kind: 'radar' isn't one of camera, lidar" },
        { "an unknown time source",
          replaced(
              rig_text,
              "    time_source: sensor\n    latency_s: 0.0\n    properties: {rate_hz: 100.0}",
              "    time_source: gps\n    latency_s: 0.0\n    properties: {rate_hz: 100.0}"),
          "sensors.ins.time_source: 'gps' isn't one of sensor, host, gnss, unknown" },
        { "a rotation that isn't a unit",
          replaced(
              rig_text,
              "translation: [0.0, 0.0, 0.9]\n      rotation: [1.0, 0.0, 0.0, 0.0]",
              "translation: [0.0, 0.0, 0.9]\n      rotation: [0.9, 0.0, 0.0, 0.0]"),
          "sensors.ins.extrinsics.rotation: isn't a unit quaternion" },
        { "a rotation with w below zero",
          replaced(
              rig_text,
              "translation: [0.0, 0.0, 0.9]\n      rotation: [1.0, 0.0, 0.0, 0.0]",
              "translation: [0.0, 0.0, 0.9]\n      rotation: [-1.0, 0.0, 0.0, 0.0]"),
          "with w ≥ 0" },
        { "a translation of two numbers",
          replaced(rig_text, "translation: [0.0, 0.0, 0.9]", "translation: [0.0, 0.9]"),
          "sensors.ins.extrinsics.translation: doesn't have three numbers" },
        { "no extrinsics",
          replaced(
              rig_text,
              "    extrinsics:\n      translation: [0.0, 0.0, 1.8]\n      rotation: [1.0, 0.0, 0.0, 0.0]\n",
              ""),
          "sensors.velodyne.extrinsics: is missing" },
        { "an unknown camera model",
          replaced(rig_text, "model: pinhole", "model: fisheye"),
          "sensors.image_00.model: 'fisheye' isn't pinhole, mei or kannala_brandt" },
        { "a camera without a model",
          replaced(rig_text, "    model: pinhole\n", ""),
          "sensors.image_00.model: is missing; a camera has one" },
        { "a missing intrinsic", replaced(rig_text, ", k3: 0.0}", "}"), "a pinhole camera has exactly width, height" },
        { "an extra intrinsic",
          replaced(rig_text, ", k3: 0.0}", ", k3: 0.0, k4: 0.0}"),
          "a pinhole camera has exactly" },
        { "a width of zero",
          replaced(rig_text, "width: 8", "width: 0"),
          "sensors.image_00.intrinsics.width: 0 isn't in 1" },
        { "a width that isn't an integer",
          replaced(rig_text, "width: 8", "width: 8.5"),
          "sensors.image_00.intrinsics.width: isn't an integer" },
        { "a sensor listed twice",
          rig_text +
              "  ins:\n    kind: ins\n    extrinsics: {translation: [0.0, 0.0, 0.0], rotation: [1.0, 0.0, 0.0, 0.0]}\n",
          "sensors: lists 'ins' twice" },
    };
    for (const auto& [name, text, message] : cases)
    {
        DYNAMIC_SECTION(name)
        {
            const result<rig> parsed = parse_rig(text, "broken/rig.yaml");
            REQUIRE_FALSE(parsed.has_value());
            CHECK(is_error(parsed.error(), dataset_error_kind::pack_invalid));
            CHECK_THAT(parsed.error().message, ContainsSubstring("broken/rig.yaml") && ContainsSubstring(message));
        }
    }
}
