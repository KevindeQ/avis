// Acceleration structures in the render graph (docs/tasks/17-rhi-ray-tracing.md §17.5): imports, build and read
// accesses, the global barriers the compiler places between them, and 17.4's ray queries run through a graph.
// [raytracing]: skipped on a device without ray tracing tier 1.1.

#include "helpers/ray_tracing_scene.h"
#include "helpers/recorded_assertions.h"
#include "helpers/render_graph_fixture.h"
#include "helpers/runtime_fixture.h"

#include "avis/graphics/buffer.h"
#include "avis/graphics/frame_scheduler.h"
#include "avis/graphics/graph_debug_information.h"
#include "avis/graphics/pass_context.h"
#include "avis/graphics/render_graph.h"
#include "avis/graphics/render_graph_compiler.h" // private, lib/avis/graphics/
#include "avis/graphics/resource.h"
#include "avis/graphics/resource_bag.h"
#include "avis/rhi/barriers.h"
#include "avis/rhi/command_list.h"
#include "avis/rhi/queue.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/resources.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

using namespace avis::graphics;
using avis::tests::render_graph_fixture;
namespace rhi = avis::rhi;
namespace scene_helpers = avis::tests::ray_tracing_scene;

namespace
{
    bool same_state(const rhi::access_state& a, const rhi::access_state& b)
    {
        return a.synchronization == b.synchronization && a.access == b.access;
    }

    // Every barrier the last compile placed, anywhere
    std::size_t barrier_count(const detail::compiled_graph& compiled)
    {
        std::size_t count = 0;
        for (const detail::barrier_batch& batch : compiled.pass_barriers)
        {
            count += batch.textures.size() + batch.buffers.size();
        }
        for (const detail::submission_batch& batch : compiled.batches)
        {
            count += batch.end_barriers.textures.size() + batch.end_barriers.buffers.size();
        }
        for (const detail::end_of_frame_list& list : compiled.end_of_frame)
        {
            count += list.barriers.textures.size() + list.barriers.buffers.size();
        }
        return count;
    }

    struct structure_data
    {
        acceleration_structure structure;
    };

    struct top_level_data
    {
        acceleration_structure bottom_level;
        acceleration_structure top_level;
    };

    // A compute pass that builds `structure`; records nothing (compile tests)
    acceleration_structure
        add_build(render_graph& graph, const std::string_view name, const acceleration_structure target)
    {
        return graph
            .add_compute_pass<structure_data>(
                name,
                [&](render_pass_builder& builder, structure_data& data) { data.structure = builder.build(target); },
                [](const structure_data&, const resource_bag&, compute_pass_context&) {})
            .structure;
    }

    // A compute pass that reads `structure` with ray queries, kept by its side effects; records nothing
    void add_trace(render_graph& graph, const acceleration_structure structure)
    {
        graph.add_compute_pass<structure_data>(
            "trace",
            [&](render_pass_builder& builder, structure_data& data)
            {
                data.structure = builder.read(structure);
                builder.set_side_effects();
            },
            [](const structure_data&, const resource_bag&, compute_pass_context&) {});
    }

    // Two structures to import, created and destroyed with the test
    struct imported_structures
    {
        rhi::ray_tracing& tracing;
        rhi::acceleration_structure_handle bottom_level;
        rhi::acceleration_structure_handle top_level;

        explicit imported_structures(rhi::ray_tracing& view) : tracing{ view }
        {
            const auto bottom = tracing.create(256, "BLAS");
            const auto top = tracing.create(512, "TLAS");
            REQUIRE(bottom.has_value());
            REQUIRE(top.has_value());
            bottom_level = *bottom;
            top_level = *top;
        }

        ~imported_structures()
        {
            tracing.destroy(bottom_level);
            tracing.destroy(top_level);
        }

        imported_structures(const imported_structures&) = delete;
        imported_structures& operator=(const imported_structures&) = delete;
    };
} // namespace

TEST_CASE("render graph: a build and a ray-query read compile to one global barrier", "[render_graph][raytracing]")
{
    render_graph_fixture fixture;
    scene_helpers::require_tier_1_1(fixture.hardware_interface);
    rhi::ray_tracing tracing{ *fixture.hardware_interface };
    const imported_structures structures{ tracing };
    render_graph& graph = fixture.graph;

    graph.reset();
    // Never built before: nothing to wait for before the build
    const acceleration_structure imported =
        graph.import_acceleration_structure("TLAS", tracing, structures.top_level, rhi::access_states::undefined);
    const acceleration_structure built = add_build(graph, "build", imported);
    CHECK(built.index() == imported.index());
    CHECK(built.version() == 1);
    add_trace(graph, built);
    graph.compile();

    const detail::compiled_graph& compiled = *graph.compiled();
    REQUIRE(compiled.order.size() == 2); // the build writes an import, so it isn't culled
    CHECK(compiled.pass_barriers[0].empty());
    const detail::barrier_batch& before_trace = compiled.pass_barriers[1];
    CHECK(before_trace.textures.empty());
    REQUIRE(before_trace.buffers.size() == 1);
    CHECK(before_trace.buffers[0].resource == imported.index());
    CHECK(same_state(before_trace.buffers[0].before, rhi::access_states::acceleration_structure_build));
    CHECK(same_state(before_trace.buffers[0].after, rhi::access_states::acceleration_structure_compute_read));
    CHECK(barrier_count(compiled) == 1); // it ends the frame in compute reads, its final state

    const graph_debug_information& information = graph.debug_information();
    REQUIRE(information.resources.size() == 1);
    CHECK(information.resources[0].is_acceleration_structure);
    CHECK_FALSE(information.resources[0].is_texture);
    CHECK(information.resources[0].imported);
    CHECK(information.resources[0].buffer.size == 512);
}

TEST_CASE("render graph: a read without a build in the frame gets no barrier", "[render_graph][raytracing]")
{
    render_graph_fixture fixture;
    scene_helpers::require_tier_1_1(fixture.hardware_interface);
    rhi::ray_tracing tracing{ *fixture.hardware_interface };
    const imported_structures structures{ tracing };
    render_graph& graph = fixture.graph;

    graph.reset();
    // By default an import starts and ends the frame in compute reads
    const acceleration_structure imported = graph.import_acceleration_structure("TLAS", tracing, structures.top_level);
    add_trace(graph, imported);
    add_trace(graph, imported); // reads merge
    graph.compile();
    CHECK(graph.compiled()->order.size() == 2);
    CHECK(barrier_count(*graph.compiled()) == 0);
}

TEST_CASE("render graph: a top-level build reads its bottom level as a build input", "[render_graph][raytracing]")
{
    render_graph_fixture fixture;
    scene_helpers::require_tier_1_1(fixture.hardware_interface);
    rhi::ray_tracing tracing{ *fixture.hardware_interface };
    const imported_structures structures{ tracing };
    render_graph& graph = fixture.graph;

    graph.reset();
    const acceleration_structure bottom = graph.import_acceleration_structure("BLAS", tracing, structures.bottom_level);
    const acceleration_structure top = graph.import_acceleration_structure("TLAS", tracing, structures.top_level);
    const acceleration_structure built_bottom = add_build(graph, "build BLAS", bottom);
    const top_level_data& top_pass = graph.add_compute_pass<top_level_data>(
        "build TLAS",
        [&](render_pass_builder& builder, top_level_data& data)
        {
            data.bottom_level = builder.read(built_bottom, acceleration_structure_read::build_input);
            data.top_level = builder.build(top);
        },
        [](const top_level_data&, const resource_bag&, compute_pass_context&) {});
    add_trace(graph, top_pass.top_level);
    graph.compile();

    const detail::compiled_graph& compiled = *graph.compiled();
    REQUIRE(compiled.order.size() == 3);
    const auto only = [](const detail::barrier_batch& batch) -> const detail::buffer_transition&
    {
        REQUIRE(batch.textures.empty());
        REQUIRE(batch.buffers.size() == 1);
        return batch.buffers[0];
    };

    // The BLAS was read last frame; the build waits for those reads
    const detail::buffer_transition& before_bottom = only(compiled.pass_barriers[0]);
    CHECK(before_bottom.resource == bottom.index());
    CHECK(same_state(before_bottom.before, rhi::access_states::acceleration_structure_compute_read));
    CHECK(same_state(before_bottom.after, rhi::access_states::acceleration_structure_build));

    // The top-level build: its input after the BLAS's build, its target after last frame's reads
    const detail::barrier_batch& before_top = compiled.pass_barriers[1];
    REQUIRE(before_top.buffers.size() == 2);
    for (const detail::buffer_transition& transition : before_top.buffers)
    {
        if (transition.resource == bottom.index())
        {
            CHECK(same_state(transition.before, rhi::access_states::acceleration_structure_build));
            CHECK(same_state(transition.after, rhi::access_states::acceleration_structure_build_input));
        }
        else
        {
            CHECK(transition.resource == top.index());
            CHECK(same_state(transition.before, rhi::access_states::acceleration_structure_compute_read));
            CHECK(same_state(transition.after, rhi::access_states::acceleration_structure_build));
        }
    }

    const detail::buffer_transition& before_trace = only(compiled.pass_barriers[2]);
    CHECK(before_trace.resource == top.index());
    CHECK(same_state(before_trace.before, rhi::access_states::acceleration_structure_build));
    CHECK(same_state(before_trace.after, rhi::access_states::acceleration_structure_compute_read));
    CHECK(barrier_count(compiled) == 4); // the BLAS ends in a read, as its final state wants
}

TEST_CASE("render graph: acceleration-structure accesses check the pass type", "[render_graph][raytracing]")
{
    render_graph_fixture fixture;
    scene_helpers::require_tier_1_1(fixture.hardware_interface);
    rhi::ray_tracing tracing{ *fixture.hardware_interface };
    const imported_structures structures{ tracing };
    render_graph& graph = fixture.graph;
    graph.reset();
    const acceleration_structure imported = graph.import_acceleration_structure("TLAS", tracing, structures.top_level);

    const avis::tests::recorded_assertions assertions;
    graph.add_graphics_pass<structure_data>(
        "ray queries in a graphics pass",
        [&](render_pass_builder& builder, structure_data& data) { data.structure = builder.read(imported); },
        [](const structure_data&, const resource_bag&, graphics_pass_context&) {});
    CHECK(assertions.count() == 1);
    CHECK(assertions.contains("ray queries need a compute pass"));

    graph.add_copy_pass<structure_data>(
        "build in a copy pass",
        [&](render_pass_builder& builder, structure_data& data) { data.structure = builder.build(imported); },
        [](const structure_data&, const resource_bag&, copy_pass_context&) {});
    CHECK(assertions.count() == 2);
    CHECK(assertions.contains("build in compute or graphics passes"));

    // A graphics pass may read a build input
    graph.add_graphics_pass<structure_data>(
        "build input in a graphics pass",
        [&](render_pass_builder& builder, structure_data& data)
        { data.structure = builder.read(imported, acceleration_structure_read::build_input); },
        [](const structure_data&, const resource_bag&, graphics_pass_context&) {});
    CHECK(assertions.count() == 2);
}

namespace
{
    struct trace_data
    {
        acceleration_structure top_level;
        buffer hits;
    };

    struct copy_data
    {
        buffer source;
        buffer destination;
    };
} // namespace

TEST_CASE("render graph: 17.4's ray queries run through a graph with the same hits", "[render_graph][raytracing]")
{
    avis::runtime runtime{ avis::tests::small_runtime_configuration() };
    render_graph_configuration configuration;
    configuration.async_compute = true;
    render_graph_fixture fixture{ avis::tests::render_graph_fixture_options{ .graph = configuration,
                                                                             .gpu_based_validation = true } };
    scene_helpers::require_tier_1_1(fixture.hardware_interface);
    rhi::resources resources{ *fixture.hardware_interface };
    rhi::ray_tracing tracing{ *fixture.hardware_interface };
    scene_helpers::two_level_scene scene{
        resources, tracing, rhi::build_flags::prefer_fast_trace, rhi::build_flags::prefer_fast_trace
    };
    scene_helpers::ray_query_kit kit{ fixture.hardware_interface, resources };

    std::vector<scene_helpers::test_ray> rays = scene_helpers::known_rays();
    const std::vector<scene_helpers::test_ray> misses = scene_helpers::missing_rays();
    rays.insert(rays.end(), misses.begin(), misses.end());
    std::vector<scene_helpers::ray_hit> expected = scene_helpers::known_hits();
    expected.resize(rays.size(), scene_helpers::miss);
    std::memcpy(resources.mapped_bytes(kit.rays).data(), rays.data(), rays.size() * sizeof(scene_helpers::test_ray));
    const auto count = static_cast<std::uint32_t>(rays.size());

    // The trace on the graphics queue, then on the compute queue after builds on the graphics queue
    for (const compute_queue_hint hint : { compute_queue_hint::graphics, compute_queue_hint::async_compute })
    {
        INFO((hint == compute_queue_hint::graphics ? "graphics queue" : "async compute"));
        std::memset(resources.mapped_bytes(kit.readback).data(), 0xCD, count * sizeof(scene_helpers::ray_hit));

        fixture.graph.reset();
        frame_token frame = fixture.begin_frame();
        render_graph& graph = fixture.graph;
        // Built every frame, so each frame's first build overwrites what the last one read
        const acceleration_structure bottom = graph.import_acceleration_structure(
            "BLAS",
            tracing,
            scene.bottom_level,
            rhi::access_states::acceleration_structure_build_input,
            rhi::access_states::acceleration_structure_build_input);
        const acceleration_structure top = graph.import_acceleration_structure("TLAS", tracing, scene.top_level);
        const buffer hits =
            graph.import_buffer("hits", kit.hits, rhi::access_states::undefined, rhi::access_states::copy_source);
        const buffer readback = graph.import_buffer(
            "readback", kit.readback, rhi::access_states::undefined, rhi::access_states::copy_destination);

        const acceleration_structure built_bottom =
            graph
                .add_compute_pass<structure_data>(
                    "build BLAS",
                    [&](render_pass_builder& builder, structure_data& data) { data.structure = builder.build(bottom); },
                    [&scene](const structure_data& data, const resource_bag& bag, compute_pass_context& context)
                    {
                        context.recorder().build(
                            bag.acceleration_structure_handle(data.structure),
                            scene.bottom_description(),
                            scene.bottom_scratch());
                    })
                .structure;
        const top_level_data& top_pass = graph.add_compute_pass<top_level_data>(
            "build TLAS",
            [&](render_pass_builder& builder, top_level_data& data)
            {
                data.bottom_level = builder.read(built_bottom, acceleration_structure_read::build_input);
                data.top_level = builder.build(top);
            },
            [&scene](const top_level_data& data, const resource_bag& bag, compute_pass_context& context)
            {
                context.recorder().build(
                    bag.acceleration_structure_handle(data.top_level), scene.top_description(), scene.top_scratch());
            });
        const trace_data& trace = graph.add_compute_pass<trace_data>(
            "trace",
            [&](render_pass_builder& builder, trace_data& data)
            {
                data.top_level = builder.read(top_pass.top_level);
                data.hits = builder.write(hits, buffer_write::uav);
            },
            [&kit, &resources, count](const trace_data& data, const resource_bag& bag, compute_pass_context& context)
            {
                rhi::compute_recorder& recorder = context.recorder();
                recorder.set_pipeline(kit.pipeline);
                const std::array<std::uint32_t, 4> constants{
                    bag.srv(data.top_level).value, resources.srv(kit.rays).value, bag.uav(data.hits).value, count
                };
                recorder.set_root_constants(0, constants);
                recorder.dispatch((count + 63) / 64, 1, 1);
            },
            hint);
        graph.add_copy_pass<copy_data>(
            "read back",
            [&](render_pass_builder& builder, copy_data& data)
            {
                data.source = builder.read(trace.hits, buffer_read::copy_source);
                data.destination = builder.write(readback, buffer_write::copy_destination);
            },
            [count](const copy_data& data, const resource_bag& bag, copy_pass_context& context)
            {
                context.recorder().copy_buffer(
                    bag.buffer_handle(data.destination),
                    0,
                    bag.buffer_handle(data.source),
                    0,
                    count * sizeof(scene_helpers::ray_hit));
            });

        graph.compile();
        const detail::compiled_graph& compiled = *graph.compiled();
        REQUIRE(compiled.order.size() == 4);
        CHECK(
            compiled.queues[2] ==
            (hint == compute_queue_hint::graphics ? rhi::queue_type::graphics : rhi::queue_type::compute));
        const auto submitted = fixture.execute(frame);
        REQUIRE(submitted.has_value());
        fixture.wait(*submitted);
        fixture.frames->end_frame(std::move(frame), submitted->last_submissions());

        std::vector<scene_helpers::ray_hit> results(count);
        std::memcpy(
            results.data(), resources.mapped_bytes(kit.readback).data(), count * sizeof(scene_helpers::ray_hit));
        scene_helpers::check_hits(results, expected);
    }
    scene_helpers::check_no_debug_layer_warnings(fixture.hardware_interface);
}
