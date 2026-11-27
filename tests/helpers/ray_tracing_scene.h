#ifndef AVIS_TESTS_HELPERS_RAY_TRACING_SCENE_H
#define AVIS_TESTS_HELPERS_RAY_TRACING_SCENE_H

// The ray-tracing tests' scene (docs/tasks/17-rhi-ray-tracing.md): a unit quad's BLAS, a TLAS of two instances of
// it, and the ray-query shader (tests/shaders/ray_query_test.cs.hlsl) with known rays and their hits. Shared by the
// RHI tests (17.2–17.4), the render-graph tests (17.5) and the repeatability test (17.6).

#include "rhi_fixture.h"
#include "rhi_test_ray_query_shader.h"

#include "avis/enum_flags.h"
#include "avis/rhi/barriers.h"
#include "avis/rhi/command_list.h"
#include "avis/rhi/configuration.h"
#include "avis/rhi/pipeline.h"
#include "avis/rhi/queue.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/rhi/resources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::tests::ray_tracing_scene
{
    using namespace avis::rhi;

    // Skips the test on a device without tier 1.1
    inline void require_tier_1_1(avis::tests::test_rhi& hardware_interface)
    {
        if (hardware_interface->capabilities().raytracing != raytracing_tier::tier_1_1)
        {
            SKIP("the adapter has no ray tracing tier 1.1");
        }
    }

    // Two triangles of a unit quad: four f32x3 positions and six u32 indices in one upload buffer
    struct quad_geometry
    {
        buffer_handle buffer;
        triangle_geometry geometry;
    };

    inline quad_geometry make_quad(resources& resources)
    {
        constexpr std::array<float, 12> positions{ 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
        constexpr std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
        const auto buffer = resources.create_buffer(
            { .size = 256,
              .usage = buffer_usage::shader_resource,
              .memory = memory_type::upload,
              .debug_name = "quad" });
        REQUIRE(buffer.has_value());
        const std::span<std::byte> bytes = resources.mapped_bytes(*buffer);
        std::memcpy(bytes.data(), positions.data(), sizeof(positions));
        std::memcpy(bytes.data() + 128, indices.data(), sizeof(indices));

        const gpu_address base = resources.buffer_address(*buffer);
        return { *buffer,
                 triangle_geometry{ .vertices = base,
                                    .vertex_count = 4,
                                    .vertex_stride = 12,
                                    .indices = { base.value + 128 },
                                    .index_count = 6 } };
    }

    inline render_hardware_interface_configuration with_gpu_validation()
    {
        render_hardware_interface_configuration configuration;
        configuration.debug.gpu_based_validation = true;
        return configuration;
    }

    inline compute_command_list acquire_compute(avis::tests::test_rhi& hardware_interface, const std::string_view name)
    {
        auto list = command_lists{ *hardware_interface }.acquire<queue_type::compute>(name);
        REQUIRE(list.has_value());
        return std::move(*list);
    }

    inline void submit_and_wait(avis::tests::test_rhi& hardware_interface, compute_command_list& list)
    {
        auto point = queue<queue_type::compute>{ *hardware_interface }.submit(std::span{ &list, 1 });
        REQUIRE(point.has_value());
        hardware_interface.wait_for(*point);
    }

    // The fixture fails a test on debug-layer errors; the builds must not cause warnings either
    inline void check_no_debug_layer_warnings(avis::tests::test_rhi& hardware_interface)
    {
        for (const std::string& line : hardware_interface.log().lines())
        {
            INFO(line);
            CHECK_FALSE(line.starts_with("[warning]"));
        }
    }

    inline std::uint64_t round_up(const std::uint64_t size)
    {
        return (size + acceleration_structure_alignment - 1) / acceleration_structure_alignment *
               acceleration_structure_alignment;
    }

    inline void barrier(compute_recorder& recorder, const access_state& before, const access_state& after)
    {
        const global_barrier entry{ .before = before, .after = after };
        recorder.barrier(std::span{ &entry, 1 }, {}, {});
    }

    // A quad's BLAS and a TLAS of two instances of it, with their scratch and instance buffers
    struct two_level_scene
    {
        resources& memory;
        ray_tracing& tracing;
        quad_geometry quad;
        avis::flags<build_flags> bottom_flags;
        avis::flags<build_flags> top_flags;
        build_sizes bottom_sizes;
        build_sizes top_sizes;
        acceleration_structure_handle bottom_level;
        acceleration_structure_handle top_level;
        buffer_handle scratch; // the BLAS's area first, then the TLAS's
        buffer_handle instances; // upload, two packed instances

        two_level_scene(
            resources& resource_view,
            ray_tracing& tracing_view,
            const avis::flags<build_flags> bottom,
            const avis::flags<build_flags> top) :
            memory{ resource_view },
            tracing{ tracing_view },
            quad{ make_quad(resource_view) },
            bottom_flags{ bottom },
            top_flags{ top }
        {
            bottom_sizes = tracing.sizes(bottom_description());
            // The instance buffer doesn't exist yet, and sizes don't depend on its address
            top_sizes = tracing.sizes(top_level_description{ .instance_count = 2, .flags = top_flags });
            auto created_bottom = tracing.create(bottom_sizes.result, "quad BLAS");
            auto created_top = tracing.create(top_sizes.result, "two-instance TLAS");
            REQUIRE(created_bottom.has_value());
            REQUIRE(created_top.has_value());
            bottom_level = *created_bottom;
            top_level = *created_top;

            const std::uint64_t scratch_size = std::max(bottom_sizes.scratch, bottom_sizes.update_scratch) +
                                               std::max(top_sizes.scratch, top_sizes.update_scratch);
            auto created_scratch = memory.create_buffer(
                { .size = scratch_size, .usage = buffer_usage::unordered_access, .debug_name = "scratch" });
            auto created_instances = memory.create_buffer(
                { .size = 2 * instance_size,
                  .usage = buffer_usage::shader_resource,
                  .memory = memory_type::upload,
                  .debug_name = "instances" });
            REQUIRE(created_scratch.has_value());
            REQUIRE(created_instances.has_value());
            scratch = *created_scratch;
            instances = *created_instances;
            write(0.0f);
        }

        ~two_level_scene()
        {
            tracing.destroy(top_level);
            tracing.destroy(bottom_level);
            memory.destroy(scratch);
            memory.destroy(instances);
            memory.destroy(quad.buffer);
        }

        two_level_scene(const two_level_scene&) = delete;
        two_level_scene& operator=(const two_level_scene&) = delete;

        bottom_level_description bottom_description() const
        {
            return { .geometries = std::span{ &quad.geometry, 1 }, .flags = bottom_flags };
        }

        top_level_description top_description() const
        {
            return { .instances = memory.buffer_address(instances), .instance_count = 2, .flags = top_flags };
        }

        gpu_address bottom_scratch() const
        {
            return memory.buffer_address(scratch);
        }

        gpu_address top_scratch() const
        {
            return { memory.buffer_address(scratch).value +
                     std::max(bottom_sizes.scratch, bottom_sizes.update_scratch) };
        }

        // Two instances of the quad, the second `shift` metres further along x than its place 2 m along it
        void write(const float shift, std::optional<acceleration_structure_handle> bottom = {})
        {
            const acceleration_structure_handle used = bottom.value_or(bottom_level);
            const std::array<instance_description, 2> packed{
                instance_description{ .instance_id = 10, .mask = 0x01, .bottom_level = used },
                instance_description{ .transform = { 1, 0, 0, 2 + shift, 0, 1, 0, 0, 0, 0, 1, 0 },
                                      .instance_id = 11,
                                      .mask = 0x02,
                                      .bottom_level = used },
            };
            REQUIRE(tracing.write_instances(packed, memory.mapped_bytes(instances)).has_value());
        }

        // The BLAS, a barrier, the TLAS that reads it, and a barrier into compute reads
        void record_builds(compute_recorder& recorder) const
        {
            recorder.build(bottom_level, bottom_description(), bottom_scratch());
            barrier(
                recorder,
                access_states::acceleration_structure_build,
                access_states::acceleration_structure_build_input);
            recorder.build(top_level, top_description(), top_scratch());
            barrier(
                recorder,
                access_states::acceleration_structure_build,
                access_states::acceleration_structure_compute_read);
        }
    };

    // One ray as ray_query_test.cs.hlsl reads it
    struct test_ray
    {
        std::array<float, 3> origin{};
        std::uint32_t mask = 0xFF;
        std::array<float, 3> direction{ 0, 0, -1 };
        float t_max = 1000.0f;
    };
    static_assert(sizeof(test_ray) == 32);

    // One result as the shader writes it
    struct ray_hit
    {
        float t = 0;
        std::uint32_t instance_id = 0;
        std::uint32_t primitive_index = 0;
        std::uint32_t hit = 0;
    };
    static_assert(sizeof(ray_hit) == 16);

    inline constexpr std::uint32_t no_id = 0xFFFF'FFFF;
    inline constexpr ray_hit miss{ -1.0f, no_id, no_id, 0 };

    inline constexpr ray_hit hit_of(const float t, const std::uint32_t instance_id, const std::uint32_t primitive_index)
    {
        return { t, instance_id, primitive_index, 1 };
    }

    // The ray-query pipeline and buffers for up to `capacity` rays: the rays in upload memory, the hits in a UAV
    // buffer copied into readback memory
    struct ray_query_kit
    {
        resources& memory;
        std::uint32_t capacity; // at most 65,535 groups of 64
        compute_pipeline_handle pipeline;
        buffer_handle rays;
        buffer_handle hits;
        buffer_handle readback;

        ray_query_kit(
            avis::tests::test_rhi& hardware_interface,
            resources& resource_view,
            const std::uint32_t ray_capacity = 64) :
            memory{ resource_view },
            capacity{ ray_capacity }
        {
            REQUIRE(capacity > 0);
            REQUIRE((capacity + 63) / 64 <= 65'535);
            pipelines pipeline_view{ *hardware_interface };
            const std::array parameters{ root_parameter{
                .kind = root_parameter_kind::constants, .shader_register = 0, .constant_count = 4 } };
            const auto signature =
                pipeline_view.create_root_signature({ .parameters = parameters, .debug_name = "ray query" });
            REQUIRE(signature.has_value());
            const auto created = pipeline_view.create_pipeline(
                compute_pipeline_description{ .root_signature = *signature,
                                              .compute_shader = std::as_bytes(std::span{ rhi_test_ray_query_shader }),
                                              .debug_name = "ray query" });
            REQUIRE(created.has_value());
            pipeline = *created;

            const auto created_rays = memory.create_buffer(
                { .size = capacity * sizeof(test_ray),
                  .usage = buffer_usage::shader_resource,
                  .memory = memory_type::upload,
                  .debug_name = "rays" });
            const auto created_hits = memory.create_buffer(
                { .size = capacity * sizeof(ray_hit),
                  .usage = buffer_usage::unordered_access | buffer_usage::copy_source,
                  .debug_name = "hits" });
            const auto created_readback = memory.create_buffer(
                { .size = capacity * sizeof(ray_hit),
                  .usage = buffer_usage::copy_destination,
                  .memory = memory_type::readback,
                  .debug_name = "hits readback" });
            REQUIRE(created_rays.has_value());
            REQUIRE(created_hits.has_value());
            REQUIRE(created_readback.has_value());
            rays = *created_rays;
            hits = *created_hits;
            readback = *created_readback;
        }

        ~ray_query_kit()
        {
            memory.destroy(rays);
            memory.destroy(hits);
            memory.destroy(readback);
        }

        ray_query_kit(const ray_query_kit&) = delete;
        ray_query_kit& operator=(const ray_query_kit&) = delete;

        // Traces `traced` against `top_level`, which a finished list built and left in compute reads
        std::vector<ray_hit> trace(
            avis::tests::test_rhi& hardware_interface,
            const ray_tracing& tracing,
            const acceleration_structure_handle top_level,
            const std::span<const test_ray> traced)
        {
            REQUIRE(traced.size() <= capacity);
            const auto count = static_cast<std::uint32_t>(traced.size());
            std::memcpy(memory.mapped_bytes(rays).data(), traced.data(), traced.size_bytes());

            compute_command_list list = acquire_compute(hardware_interface, "ray queries");
            list.set_pipeline(pipeline);
            const std::array<std::uint32_t, 4> constants{
                tracing.shader_resource(top_level).value, memory.srv(rays).value, memory.uav(hits).value, count
            };
            list.set_root_constants(0, constants);
            list.dispatch((count + 63) / 64, 1, 1);
            const std::array barriers{ buffer_barrier{
                .buffer = hits,
                .before = { pipeline_synchronization::compute_shading, resource_access::unordered_access },
                .after = { pipeline_synchronization::copy, resource_access::copy_source } } };
            list.barrier({}, barriers, {});
            list.copy_buffer(readback, 0, hits, 0, count * sizeof(ray_hit));
            submit_and_wait(hardware_interface, list);

            std::vector<ray_hit> results(count);
            std::memcpy(results.data(), memory.mapped_bytes(readback).data(), count * sizeof(ray_hit));
            return results;
        }
    };

    inline void check_hits(const std::span<const ray_hit> actual, const std::span<const ray_hit> expected)
    {
        REQUIRE(actual.size() == expected.size());
        for (std::size_t index = 0; index < actual.size(); ++index)
        {
            INFO(std::format("ray {}", index));
            CHECK(actual[index].hit == expected[index].hit);
            CHECK(actual[index].instance_id == expected[index].instance_id);
            CHECK(actual[index].primitive_index == expected[index].primitive_index);
            CHECK(std::abs(actual[index].t - expected[index].t) <= 1e-5f);
        }
    }

    // A ray from `origin` to `target`, ending 1 m past it
    inline test_ray
        ray_towards(const std::array<float, 3> origin, const std::array<float, 3> target, const std::uint32_t mask)
    {
        const std::array<float, 3> delta{ target[0] - origin[0], target[1] - origin[1], target[2] - origin[2] };
        const float length = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        return { .origin = origin,
                 .mask = mask,
                 .direction = { delta[0] / length, delta[1] / length, delta[2] / length },
                 .t_max = length + 1.0f };
    }

    // The two-level scene (17.3): instance 10 is the unit quad at x 0…1 (mask 1), instance 11 the same at x 2…3
    // (mask 2), both in z = 0. Triangle 0 is below the quad's diagonal (y < x), triangle 1 above it.
    inline std::vector<test_ray> known_rays(const std::uint32_t mask = 0xFF)
    {
        return {
            { .origin = { 0.75f, 0.25f, 5 }, .mask = mask },
            { .origin = { 0.25f, 0.75f, 3 }, .mask = mask },
            { .origin = { 2.75f, 0.25f, 4 }, .mask = mask },
            { .origin = { 2.25f, 0.75f, 2.5f }, .mask = mask },
            { .origin = { 0.75f, 0.25f, -2 }, .mask = mask, .direction = { 0, 0, 1 } }, // from below
            ray_towards({ 0.25f, 0.25f, 2 }, { 2.75f, 0.25f, 0 }, mask), // slanted, over the first instance
        };
    }

    // What known_rays hit: rays 0, 1 and 4 the first instance, rays 2, 3 and 5 the second
    inline std::vector<ray_hit> known_hits()
    {
        return { hit_of(5, 10, 0),    hit_of(3, 10, 1), hit_of(4, 11, 0),
                 hit_of(2.5f, 11, 1), hit_of(2, 10, 0), hit_of(std::sqrt(2.5f * 2.5f + 2.0f * 2.0f), 11, 0) };
    }

    // Rays that hit nothing whatever the mask
    inline std::vector<test_ray> missing_rays()
    {
        return {
            { .origin = { 1.5f, 0.5f, 5 } }, // between the instances
            { .origin = { 3.5f, 0.5f, 5 } }, // past the second
            { .origin = { 0.75f, 0.25f, 5 }, .direction = { 0, 0, 1 } }, // away from the first
            { .origin = { 0.75f, 0.25f, 5 }, .t_max = 4.0f }, // stops short of it
        };
    }

    // Builds the scene's BLAS and TLAS in one list, which leaves the TLAS in compute reads
    inline void build_scene(avis::tests::test_rhi& hardware_interface, const two_level_scene& scene)
    {
        compute_command_list list = acquire_compute(hardware_interface, "scene build");
        scene.record_builds(list);
        submit_and_wait(hardware_interface, list);
    }
} // namespace avis::tests::ray_tracing_scene

#endif
