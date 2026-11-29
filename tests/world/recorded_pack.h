#ifndef AVIS_TESTS_WORLD_RECORDED_PACK_H
#define AVIS_TESTS_WORLD_RECORDED_PACK_H

// Recordings for the World's tests (docs/tasks/19-world.md §19.13): the checked-in straight drive as a sensor_bench's
// main drive, and small sequence packs written to disk with lidars only.

#include "dataset/dataset_test_support.h"
#include "world/routes.h"
#include "world/sensor_bench.h"

#include "avis/dataset/blob_reader.h"
#include "avis/world_asset/routes.h"

#include <Eigen/Core>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace avis::tests
{
    inline constexpr double straight_drive_mps = 10.0;

    // The straight drive as the bench's main drive, t = 0 at its first frame, the vehicle driving east along the road
    inline void play_straight_drive(sensor_bench& bench)
    {
        world::loaded_run& run = bench.run();
        for (world_asset::drive& drive : run.manifest.drives)
        {
            if (drive.main)
            {
                drive.recording_id = "straight_drive";
            }
        }
        run.window_start_ns = dataset::time_base_ns;
        world::run_route route;
        route.route.name = std::string{ world_asset::recorded_drive_route };
        route.route.anchor = run.frame.anchor;
        for (std::size_t frame = 0; frame < dataset::frame_count; ++frame)
        {
            const Eigen::Vector3d position =
                bench.road() + Eigen::Vector3d{ straight_drive_mps * 0.1 * static_cast<double>(frame), 0.0, 0.0 };
            route.route.points.push_back(position);
            route.route.timed.push_back(
                { .time_ns = dataset::frame_timestamp(frame), .pose = { .translation = position } });
        }
        run.routes = { std::move(route) };
    }

    inline std::vector<std::byte> sweep_payload(const avis::dataset::lidar_sweep& sweep)
    {
        dataset::byte_writer writer;
        writer.put(static_cast<std::uint32_t>(sweep.point_count())).put(sweep.channels);
        for (const Eigen::Vector3f& position : sweep.positions)
        {
            writer.put(position.x()).put(position.y()).put(position.z());
        }
        for (const float intensity : sweep.intensity)
        {
            writer.put(intensity);
        }
        for (const std::uint8_t ring : sweep.ring)
        {
            writer.put(ring);
        }
        for (const std::int32_t offset : sweep.time_offset_ns)
        {
            writer.put(offset);
        }
        return std::move(writer.bytes());
    }

    struct recorded_sweep
    {
        std::int64_t timestamp_ns = 0;
        avis::dataset::lidar_sweep sweep;
    };

    // A pack <root>/<id> with the lidars, each with the sweeps (all of one channel mask) and 1.8 m above the vehicle's
    // origin; without lidars, an empty rig. The hashes aren't the files'.
    inline void write_recording(
        const std::filesystem::path& root,
        const std::string& id,
        const std::vector<std::string>& lidars,
        const std::vector<recorded_sweep>& sweeps)
    {
        const std::filesystem::path directory = root / id;
        std::filesystem::create_directories(directory);
        std::string channels;
        const std::uint8_t mask = sweeps.empty() ? std::uint8_t{ 0 } : sweeps.front().sweep.channels;
        for (const auto& [bit, name] : { std::pair{ avis::dataset::lidar_intensity, "intensity" },
                                         std::pair{ avis::dataset::lidar_ring, "ring" },
                                         std::pair{ avis::dataset::lidar_time_offset, "time_offset" } })
        {
            if ((mask & bit) != 0)
            {
                channels += std::format("{}{}", channels.empty() ? "" : ", ", name);
            }
        }

        std::string streams;
        std::string sensors;
        for (const std::string& lidar : lidars)
        {
            dataset::byte_writer blob;
            blob.put_text("AVBL").put<std::uint32_t>(1).put<std::uint64_t>(sweeps.size());
            dataset::test_stream index{ .types = { avis::dataset::data_type::int64,
                                                   avis::dataset::data_type::uint64,
                                                   avis::dataset::data_type::uint32 } };
            for (const recorded_sweep& sweep : sweeps)
            {
                const std::vector<std::byte> payload = sweep_payload(sweep.sweep);
                dataset::byte_writer record;
                record.put(sweep.timestamp_ns)
                    .put(static_cast<std::uint64_t>(blob.size()))
                    .put(static_cast<std::uint32_t>(payload.size()));
                index.records.push_back(std::move(record.bytes()));
                blob.put_bytes(payload);
            }
            dataset::write_bytes(directory / (lidar + ".avs"), dataset::pack_bytes({ index }, 8192));
            dataset::write_bytes(directory / (lidar + ".avd"), blob.bytes());
            streams += std::format(
                "  {0}: {{file: {0}.avs, blob: {0}.avd, records: {1}, rate_hz: 10.0, channels: [{2}], "
                "xxh3: 0000000000000000, blob_xxh3: 0000000000000000}}\n",
                lidar,
                sweeps.size(),
                channels);
            sensors += std::format(
                "  {0}:\n    kind: lidar\n    stream: {0}\n    model: generic\n"
                "    extrinsics: {{translation: [0.0, 0.0, 1.8], rotation: [1.0, 0.0, 0.0, 0.0]}}\n"
                "    time_source: sensor\n    latency_s: 0.0\n",
                lidar);
        }
        const std::string manifest = std::format(
            "avis_pack: 2\ndataset: synthetic\nsequence: {}\nsource_version: '1'\npacker_version: 0.2.0\n"
            "adapter: {{name: synthetic, version: 0.1.0}}\ntime_base_ns: 0\nepoch: 2020.7\n"
            "geo_frame: {{kind: local_enu, origin: {{latitude_deg: 49.0, longitude_deg: 8.4, height_m: 115.0}}}}\n"
            "split: train\nproducts: none\nrig: {{file: rig.yaml, sensors: {}, xxh3: 0000000000000000}}\n"
            "streams:{}\n{}content_hash: 0000000000000000\n",
            id,
            lidars.size(),
            streams.empty() ? " {}" : "",
            streams);
        const std::string rig =
            std::format("avis_rig: 1\nvehicle: {{}}\nsensors:{}\n{}", sensors.empty() ? " {}" : "", sensors);
        dataset::write_bytes(directory / "manifest.yaml", std::as_bytes(std::span{ manifest }));
        dataset::write_bytes(directory / "rig.yaml", std::as_bytes(std::span{ rig }));
    }
} // namespace avis::tests

#endif
