// GPU lidar repeatability (docs/tasks/17-rhi-ray-tracing.md §17.6, docs/design/19-rhi-ray-tracing.md §5, §6, A-93):
// a world's leaf tiles go into one BLAS each and a TLAS in tile-id order, a fixed HDL-64E-like grid of rays is traced
// from three poses, and the hits are hashed. Then the device is destroyed, a fresh one is created and it's done again:
// the two hashes must match. A mismatch means GPU lidar isn't deterministic on this GPU and driver.
//
// The world is the two-tile test pack (tests/data/world_asset/two_tiles) until the synthetic test world (task 18.9)
// is checked in; its leaf tiles are loaded with 16.6's loader and carried into the first tile's run frame.
// [raytracing]: skipped on a device without ray tracing tier 1.1.

#include "helpers/ray_tracing_scene.h"
#include "helpers/rhi_fixture.h"
#include "helpers/runtime_fixture.h"
#include "world_asset/world_asset_test_support.h"

#include "avis/geo/frames.h"
#include "avis/rhi/barriers.h"
#include "avis/rhi/command_list.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/rhi/resources.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/bounds.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <xxhash.h>

namespace
{
    using namespace avis::rhi;
    using namespace avis::tests::ray_tracing_scene;

    // The leaf tiles of the test pack, in tile-id order, in the first tile's run frame
    std::vector<avis::world_asset::run_tile> load_world()
    {
        auto pack = avis::world_asset::world_asset_pack::open(avis::tests::world_asset::fixture_directory());
        REQUIRE(pack.has_value());
        std::vector<avis::world_asset::tile_entry> leaves;
        for (const avis::world_asset::tile_entry& entry : pack->index().tiles()) // sorted by (tile, lod)
        {
            if (entry.lod == avis::geo::leaf_level)
            {
                leaves.push_back(entry);
            }
        }
        REQUIRE_FALSE(leaves.empty());
        const auto frame = avis::geo::make_run_frame(leaves.front().anchor);
        REQUIRE(frame.has_value());

        avis::scene::asset_cache cache{ avis::runtime::io_context() };
        std::vector<avis::world_asset::run_tile> tiles;
        for (const avis::world_asset::tile_entry& entry : leaves)
        {
            auto mesh = avis::threading::sync_wait_result(avis::world_asset::load_tile(cache, *pack, entry));
            REQUIRE(mesh.has_value());
            tiles.push_back(avis::world_asset::to_run_frame(*mesh, *frame));
        }
        return tiles;
    }

    // An HDL-64E-like pattern (19 §6): 64 channels, the upper 32 from +2° down in steps of 1/3°, the lower 32 from
    // −8.83° down in steps of 1/2°, every `azimuth_step_deg` around, from a sensor 1.73 m above the ground at each pose
    std::vector<test_ray> lidar_rays(const std::span<const std::array<float, 3>> poses, const float azimuth_step_deg)
    {
        std::array<double, 64> elevations{};
        for (std::size_t channel = 0; channel < 32; ++channel)
        {
            elevations[channel] = 2.0 - static_cast<double>(channel) / 3.0;
            elevations[32 + channel] = -8.83 - 0.5 * static_cast<double>(channel);
        }
        const auto azimuths = static_cast<std::size_t>(std::lround(360.0 / azimuth_step_deg));

        std::vector<test_ray> rays;
        rays.reserve(poses.size() * elevations.size() * azimuths);
        for (const std::array<float, 3>& pose : poses)
        {
            for (std::size_t step = 0; step < azimuths; ++step)
            {
                const double azimuth = static_cast<double>(step) * azimuth_step_deg * std::numbers::pi / 180.0;
                for (const double elevation_deg : elevations)
                {
                    const double elevation = elevation_deg * std::numbers::pi / 180.0;
                    rays.push_back(
                        { .origin = pose,
                          .direction = { static_cast<float>(std::cos(elevation) * std::cos(azimuth)),
                                         static_cast<float>(std::cos(elevation) * std::sin(azimuth)),
                                         static_cast<float>(std::sin(elevation)) },
                          .t_max = 120.0f });
                }
            }
        }
        return rays;
    }

    // Three poses over the world: its centre and a quarter of its extent either side along x
    std::array<std::array<float, 3>, 3> poses_over(const std::span<const avis::world_asset::run_tile> tiles)
    {
        avis::scene::aabb bounds;
        for (const avis::world_asset::run_tile& tile : tiles)
        {
            bounds.extend(tile.bounds);
        }
        REQUIRE_FALSE(bounds.empty());
        const Eigen::Vector3f centre = (bounds.minimum + bounds.maximum) / 2.0f;
        const float quarter = (bounds.maximum.x() - bounds.minimum.x()) / 4.0f;
        const float height = bounds.maximum.z() + 1.73f;
        return { std::array{ centre.x(), centre.y(), height },
                 std::array{ centre.x() - quarter, centre.y(), height },
                 std::array{ centre.x() + quarter, centre.y(), height } };
    }

    struct traced_world
    {
        std::string adapter;
        std::uint64_t driver_version = 0;
        std::vector<ray_hit> hits;
        std::uint64_t hash = 0;
    };

    // XXH3-64 of {t, instance id, primitive index} per ray, in ray order; the hit flag follows from the ids
    std::uint64_t hash_hits(const std::span<const ray_hit> hits)
    {
        std::vector<std::uint32_t> words;
        words.reserve(hits.size() * 3);
        for (const ray_hit& hit : hits)
        {
            std::uint32_t t = 0;
            std::memcpy(&t, &hit.t, sizeof(t));
            words.insert(words.end(), { t, hit.instance_id, hit.primitive_index });
        }
        return XXH3_64bits(words.data(), words.size() * sizeof(std::uint32_t));
    }

    // One BLAS per tile and a TLAS of them in tile-id order (instance id = position), traced in a device of its own
    traced_world
        trace_world(const std::span<const avis::world_asset::run_tile> tiles, const std::span<const test_ray> rays)
    {
        avis::tests::test_rhi hardware_interface;
        require_tier_1_1(hardware_interface);
        resources memory{ *hardware_interface };
        ray_tracing tracing{ *hardware_interface };

        struct tile_structure
        {
            buffer_handle geometry_buffer;
            triangle_geometry geometry;
            build_sizes sizes;
            acceleration_structure_handle structure;
            std::uint64_t scratch_offset = 0;
        };
        std::vector<tile_structure> structures(tiles.size());
        std::uint64_t scratch_size = 0;
        for (std::size_t index = 0; index < tiles.size(); ++index)
        {
            const avis::world_asset::run_tile& tile = tiles[index];
            tile_structure& entry = structures[index];
            const std::uint64_t position_bytes = tile.positions.size() * 12;
            const std::uint64_t index_offset = round_up(position_bytes);
            const auto buffer = memory.create_buffer(
                { .size = index_offset + tile.indices.size() * sizeof(std::uint32_t),
                  .usage = buffer_usage::shader_resource,
                  .memory = memory_type::upload,
                  .debug_name = "tile geometry" });
            REQUIRE(buffer.has_value());
            entry.geometry_buffer = *buffer;
            const std::span<std::byte> bytes = memory.mapped_bytes(*buffer);
            for (std::size_t vertex = 0; vertex < tile.positions.size(); ++vertex)
            {
                std::memcpy(bytes.data() + vertex * 12, tile.positions[vertex].data(), 12);
            }
            std::memcpy(bytes.data() + index_offset, tile.indices.data(), tile.indices.size() * sizeof(std::uint32_t));

            const gpu_address base = memory.buffer_address(*buffer);
            entry.geometry = { .vertices = base,
                               .vertex_count = static_cast<std::uint32_t>(tile.positions.size()),
                               .indices = { base.value + index_offset },
                               .index_count = static_cast<std::uint32_t>(tile.indices.size()) };
            const bottom_level_description description{ .geometries = std::span{ &entry.geometry, 1 },
                                                        .flags = build_flags::prefer_fast_trace };
            entry.sizes = tracing.sizes(description);
            const auto structure = tracing.create(entry.sizes.result, "tile BLAS");
            REQUIRE(structure.has_value());
            entry.structure = *structure;
            entry.scratch_offset = scratch_size;
            scratch_size += entry.sizes.scratch;
        }

        std::vector<instance_description> instances;
        for (std::size_t index = 0; index < structures.size(); ++index)
        {
            instances.push_back(
                { .instance_id = static_cast<std::uint32_t>(index), .bottom_level = structures[index].structure });
        }
        const auto instance_buffer = memory.create_buffer(
            { .size = instances.size() * instance_size,
              .usage = buffer_usage::shader_resource,
              .memory = memory_type::upload,
              .debug_name = "tile instances" });
        REQUIRE(instance_buffer.has_value());
        REQUIRE(tracing.write_instances(instances, memory.mapped_bytes(*instance_buffer)).has_value());
        const top_level_description top{ .instances = memory.buffer_address(*instance_buffer),
                                         .instance_count = static_cast<std::uint32_t>(instances.size()),
                                         .flags = build_flags::prefer_fast_trace };
        const build_sizes top_sizes = tracing.sizes(top);
        const auto top_level = tracing.create(top_sizes.result, "world TLAS");
        REQUIRE(top_level.has_value());
        const std::uint64_t top_scratch_offset = scratch_size;
        scratch_size += top_sizes.scratch;
        const auto scratch = memory.create_buffer(
            { .size = scratch_size, .usage = buffer_usage::unordered_access, .debug_name = "scratch" });
        REQUIRE(scratch.has_value());

        // The builds in id order, one list
        compute_command_list list = acquire_compute(hardware_interface, "world builds");
        for (const tile_structure& entry : structures)
        {
            list.build(
                entry.structure,
                { .geometries = std::span{ &entry.geometry, 1 }, .flags = build_flags::prefer_fast_trace },
                { memory.buffer_address(*scratch).value + entry.scratch_offset });
        }
        barrier(list, access_states::acceleration_structure_build, access_states::acceleration_structure_build_input);
        list.build(*top_level, top, { memory.buffer_address(*scratch).value + top_scratch_offset });
        barrier(list, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
        submit_and_wait(hardware_interface, list);

        traced_world traced;
        {
            ray_query_kit kit{ hardware_interface, memory, static_cast<std::uint32_t>(rays.size()) };
            traced.hits = kit.trace(hardware_interface, tracing, *top_level, rays);
        }
        traced.hash = hash_hits(traced.hits);
        traced.adapter = hardware_interface->capabilities().adapter_name;
        traced.driver_version = hardware_interface->capabilities().driver_version;

        tracing.destroy(*top_level);
        for (const tile_structure& entry : structures)
        {
            tracing.destroy(entry.structure);
            memory.destroy(entry.geometry_buffer);
        }
        memory.destroy(*instance_buffer);
        memory.destroy(*scratch);
        return traced;
    }
} // namespace

TEST_CASE("driver versions format as four parts", "[rhi][unit]")
{
    CHECK(driver_version_string(0) == "unknown");
    CHECK(driver_version_string(0x0020'0000'7D1D'07DA) == "32.0.32029.2010");
    CHECK(driver_version_string(0xFFFF'0001'0002'0003) == "65535.1.2.3");
}

TEST_CASE("GPU ray queries give the same hits in two fresh devices", "[rhi][raytracing]")
{
    const avis::runtime runtime{ avis::tests::small_runtime_configuration() };
    const std::vector<avis::world_asset::run_tile> tiles = load_world();
    const std::array<std::array<float, 3>, 3> poses = poses_over(tiles);
    const std::vector<test_ray> rays = lidar_rays(poses, 1.0f);
    REQUIRE(rays.size() == 3 * 64 * 360);

    const traced_world first = trace_world(tiles, rays);
    const traced_world second = trace_world(tiles, rays);

    // The world must be hit, by every instance, or the hash says little
    std::size_t hit_count = 0;
    std::vector<bool> instance_hit(tiles.size(), false);
    for (const ray_hit& hit : first.hits)
    {
        if (hit.hit != 0)
        {
            ++hit_count;
            REQUIRE(hit.instance_id < tiles.size());
            instance_hit[hit.instance_id] = true;
        }
    }
    // The test pack's leaf tiles are small (about 2.5 % of the rays hit them), so a floor rather than a fraction
    CHECK(hit_count >= 1000);
    CHECK(std::ranges::all_of(instance_hit, [](const bool hit) { return hit; }));

    // For 13 §6's per-GPU reference hashes (D-301)
    WARN(
        std::format(
            "ray-tracing repeatability: {}, driver {}, {} tiles, {} rays, {} hits, hash {:016x}",
            first.adapter,
            driver_version_string(first.driver_version),
            tiles.size(),
            rays.size(),
            hit_count,
            first.hash));

    CHECK(first.driver_version != 0);
    CHECK(second.adapter == first.adapter);
    CHECK(second.driver_version == first.driver_version);
    CHECK(second.hash == first.hash);
    std::size_t differing = 0;
    for (std::size_t index = 0; index < rays.size(); ++index)
    {
        const bool same = std::memcmp(&first.hits[index], &second.hits[index], sizeof(ray_hit)) == 0;
        differing += same ? 0 : 1;
    }
    CHECK(differing == 0);
}
