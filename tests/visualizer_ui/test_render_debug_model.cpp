// 12.15: ui::render_debug_model (the Render Debug panel) and ui::render_options_model (the Render menu)

#include "ui/render_debug_model.h"
#include "ui/render_options_model.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <optional>
#include <vector>

namespace
{
    namespace rendering = avis::visualizer::rendering;
    namespace rhi = avis::rhi;
    namespace graphics = avis::graphics;
    using avis::visualizer::ui::render_debug_model;
    using avis::visualizer::ui::render_options_model;
    using avis::visualizer::ui::render_pass_model;
    using avis::visualizer::ui::render_resource_model;

    rendering::frame_resource_information texture(
        const char* const name,
        const rhi::format format,
        const std::uint32_t width,
        const std::uint32_t height,
        const bool aliased = false,
        const std::uint32_t mips = 1,
        const std::uint32_t layers = 1)
    {
        rendering::frame_resource_information resource;
        resource.name = name;
        resource.is_texture = true;
        resource.texture.size = graphics::absolute(width, height);
        resource.texture.format = format;
        resource.texture.mip_levels = mips;
        resource.texture.depth_or_layers = layers;
        resource.aliased = aliased;
        return resource;
    }

    rendering::frame_debug_information information()
    {
        rendering::frame_debug_information value;
        value.passes = {
            { .name = "main/depth_prepass", .queue = rhi::queue_type::graphics, .gpu_milliseconds = 0.25 },
            { .name = "main/light_cull",
              .type = graphics::pass_type::compute,
              .queue = rhi::queue_type::compute,
              .gpu_milliseconds = 0.125 },
            { .name = "main/picking", .culled = true },
        };
        value.resources = {
            texture("main/gbuffer_normal", rhi::format::rg16_unorm, 1920, 1080, true),
            texture("main/depth", rhi::format::d32_float, 1920, 1080),
            texture("main/depth_mips", rhi::format::rg32_float, 960, 540, false, 10),
            texture("main/shadow_map", rhi::format::d32_float, 2048, 2048, false, 1, 4),
            texture("main/cascade_index", rhi::format::r8_uint, 1920, 1080),
            texture("main/ldr_color", rhi::format::rgba8_unorm, 1920, 1080),
            texture("main/taa_history_current", rhi::format::rgba16_float, 1920, 1080),
            texture("screenshot/gbuffer_normal", rhi::format::rg16_unorm, 3840, 2160),
        };
        rendering::frame_resource_information clusters;
        clusters.name = "main/cluster_lights";
        clusters.is_texture = false;
        clusters.buffer.size = 3 * 1024 * 1024;
        value.resources.push_back(clusters);
        value.transient_heap_size = 64ull * 1024 * 1024;
        value.aliased_bytes = 96ull * 1024 * 1024;
        value.non_aliased_bytes = 32ull * 1024 * 1024;
        value.renderer.last_frame_index = 42;
        return value;
    }

    // The row of `name`, or -1
    int row_of(const QAbstractItemModel& model, const QString& name)
    {
        for (int row = 0; row < model.rowCount(); ++row)
        {
            if (model.index(row, 0).data(render_resource_model::name_role).toString() == name)
            {
                return row;
            }
        }
        return -1;
    }

    struct sent
    {
        std::vector<std::vector<rendering::debug_selection>> blits;
        std::vector<rendering::inspector_request> inspections;
    };

    std::unique_ptr<render_debug_model> make_model(sent& out)
    {
        return std::make_unique<render_debug_model>(
            [&out](std::vector<rendering::debug_selection> blits) { out.blits.push_back(std::move(blits)); },
            [&out](const rendering::inspector_request request) { out.inspections.push_back(request); });
    }

    rendering::inspector_result inspected(
        const char* const resource, const std::array<float, 4> value, const std::array<std::uint32_t, 4> bits = {})
    {
        return { .view = "main",
                 .resource = resource,
                 .value = rendering::inspected_value{ .texel = { 3, 4 }, .value = value, .bits = bits } };
    }

    class render_debug_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void passes_map_to_rows()
        {
            sent out;
            const auto model = make_model(out);
            QAbstractItemModel& passes = *qobject_cast<QAbstractItemModel*>(model->passes());
            QAbstractItemModelTester tester{ &passes, QAbstractItemModelTester::FailureReportingMode::QtTest };
            model->set_information(information());

            QCOMPARE(passes.rowCount(), 3);
            const QModelIndex depth = passes.index(0, 0);
            QCOMPARE(depth.data(render_pass_model::name_role).toString(), QStringLiteral("main/depth_prepass"));
            QCOMPARE(depth.data(render_pass_model::queue_role).toString(), QStringLiteral("graphics"));
            QCOMPARE(depth.data(render_pass_model::gpu_role).toString(), QStringLiteral("0.250 ms"));
            QCOMPARE(depth.data(render_pass_model::culled_role).toBool(), false);
            const QModelIndex cull = passes.index(1, 0);
            QCOMPARE(cull.data(render_pass_model::queue_role).toString(), QStringLiteral("compute"));
            QVERIFY(
                cull.data(render_pass_model::queue_colour_role).value<QColor>() !=
                depth.data(render_pass_model::queue_colour_role).value<QColor>());
            const QModelIndex picking = passes.index(2, 0);
            QCOMPARE(picking.data(render_pass_model::culled_role).toBool(), true);
            QCOMPARE(picking.data(render_pass_model::gpu_role).toString(), QString{});

            QCOMPARE(model->summary(), QStringLiteral("frame 42: 3 passes (1 culled), 9 resources"));
            QCOMPARE(
                model->memory(),
                QStringLiteral(
                    "transient heap 64.0 MB for 128.0 MB of resources: 96.0 MB aliased, 32.0 MB not aliased "
                    "(aliasing saves 50%)"));
        }

        void resources_map_to_rows()
        {
            sent out;
            const auto model = make_model(out);
            QAbstractItemModel& resources = *qobject_cast<QAbstractItemModel*>(model->resources());
            QAbstractItemModelTester tester{ &resources, QAbstractItemModelTester::FailureReportingMode::QtTest };
            model->set_information(information());

            QCOMPARE(resources.rowCount(), 9);
            const QModelIndex normal = resources.index(row_of(resources, "main/gbuffer_normal"), 0);
            QCOMPARE(normal.data(render_resource_model::kind_role).toString(), QStringLiteral("texture"));
            QCOMPARE(normal.data(render_resource_model::format_role).toString(), QStringLiteral("rg16_unorm"));
            QCOMPARE(normal.data(render_resource_model::size_role).toString(), QStringLiteral("1920 × 1080"));
            QCOMPARE(normal.data(render_resource_model::aliased_role).toBool(), true);
            QCOMPARE(normal.data(render_resource_model::selectable_role).toBool(), true);

            const QModelIndex mips = resources.index(row_of(resources, "main/depth_mips"), 0);
            QCOMPARE(mips.data(render_resource_model::size_role).toString(), QStringLiteral("960 × 540, 10 mips"));
            const QModelIndex shadows = resources.index(row_of(resources, "main/shadow_map"), 0);
            QCOMPARE(shadows.data(render_resource_model::size_role).toString(), QStringLiteral("2048 × 2048 × 4"));
            const QModelIndex clusters = resources.index(row_of(resources, "main/cluster_lights"), 0);
            QCOMPARE(clusters.data(render_resource_model::kind_role).toString(), QStringLiteral("buffer"));
            QCOMPARE(clusters.data(render_resource_model::size_role).toString(), QStringLiteral("3.0 MB"));
            QCOMPARE(clusters.data(render_resource_model::selectable_role).toBool(), true);

            // What the debug blit draws into, a history, another view's
            for (const char* const name : { "main/ldr_color", "main/taa_history_current", "screenshot/gbuffer_normal" })
            {
                QCOMPARE(
                    resources.index(row_of(resources, name), 0).data(render_resource_model::selectable_role).toBool(),
                    false);
            }
        }

        void same_rows_are_updated_in_place()
        {
            sent out;
            const auto model = make_model(out);
            QAbstractItemModel& passes = *qobject_cast<QAbstractItemModel*>(model->passes());
            model->set_information(information());
            const QPersistentModelIndex kept = passes.index(1, 0);

            QSignalSpy resets{ &passes, &QAbstractItemModel::modelReset };
            QSignalSpy changes{ &passes, &QAbstractItemModel::dataChanged };
            rendering::frame_debug_information next = information();
            next.passes[1].gpu_milliseconds = 0.5;
            model->set_information(next);
            QCOMPARE(resets.count(), 0);
            QCOMPARE(changes.count(), 1);
            QVERIFY(kept.isValid());
            QCOMPARE(kept.data(render_pass_model::gpu_role).toString(), QStringLiteral("0.500 ms"));

            // Another graph: the rows are new
            next.passes.pop_back();
            model->set_information(next);
            QCOMPARE(resets.count(), 1);
            QCOMPARE(passes.rowCount(), 2);
        }

        void a_selection_sends_its_debug_selection()
        {
            sent out;
            const auto model = make_model(out);
            model->set_information(information());
            QSignalSpy changed{ model.get(), &render_debug_model::selection_changed };

            model->selectResource("main/gbuffer_normal");
            QCOMPARE(out.blits.size(), std::size_t{ 1 });
            QCOMPARE(out.blits.back().size(), std::size_t{ 1 });
            rendering::debug_selection selection = out.blits.back().front();
            QCOMPARE(selection.resource, std::string{ "main/gbuffer_normal" });
            QCOMPARE(selection.mode, rendering::debug_blit_mode::normal_octahedral);
            QCOMPARE(selection.picture_in_picture.has_value(), false);
            QVERIFY(model->shown());
            QVERIFY(changed.count() >= 1);
            const QAbstractItemModel& resources = *qobject_cast<QAbstractItemModel*>(model->resources());
            QCOMPARE(
                resources.index(row_of(resources, "main/gbuffer_normal"), 0)
                    .data(render_resource_model::selected_role)
                    .toBool(),
                true);

            // Each setting goes out as it changes
            model->set_mode(static_cast<int>(rendering::debug_blit_mode::raw));
            model->set_channels(rendering::debug_channel_red | rendering::debug_channel_green);
            model->set_range_minimum(0.25);
            model->set_range_maximum(0.75);
            model->set_scale(0.5);
            model->set_corner(static_cast<int>(rendering::view_corner::top_left));
            model->set_picture_in_picture(true);
            selection = out.blits.back().front();
            QCOMPARE(selection.mode, rendering::debug_blit_mode::raw);
            QCOMPARE(selection.channels, std::uint8_t{ rendering::debug_channel_red | rendering::debug_channel_green });
            QCOMPARE(selection.range_minimum, 0.25f);
            QCOMPARE(selection.range_maximum, 0.75f);
            QVERIFY(selection.picture_in_picture.has_value());
            QCOMPARE(selection.picture_in_picture->corner, rendering::view_corner::top_left);
            QCOMPARE(selection.picture_in_picture->scale, 0.5f);

            // No channel at all isn't a selection the blit can show; an unchanged value sends nothing
            const std::size_t sends = out.blits.size();
            model->set_channels(0);
            model->set_mode(model->mode());
            QCOMPARE(out.blits.size(), sends);

            // Mips and slices stay within the resource
            model->selectResource("main/depth_mips");
            QCOMPARE(out.blits.back().front().mode, rendering::debug_blit_mode::depth_linear);
            QCOMPARE(out.blits.back().front().range_maximum, 200.0f);
            QCOMPARE(out.blits.back().front().picture_in_picture.has_value(), true); // the layout is kept
            QCOMPARE(model->mip_count(), 10);
            model->set_mip(25);
            QCOMPARE(out.blits.back().front().mip, 9u);
            model->selectResource("main/shadow_map");
            QCOMPARE(model->slice_count(), 4);
            model->set_slice(2);
            QCOMPARE(out.blits.back().front().slice, 2u);
            QCOMPARE(out.blits.back().front().mip, 0u);

            model->selectResource("main/cluster_lights");
            QCOMPARE(out.blits.back().front().mode, rendering::debug_blit_mode::cluster_light_count);

            // Hidden, then shown again with the same settings
            model->set_shown(false);
            QVERIFY(out.blits.back().empty());
            QCOMPARE(model->selection().has_value(), false);
            model->set_shown(true);
            QCOMPARE(out.blits.back().front().resource, std::string{ "main/cluster_lights" });

            model->clearSelection();
            QVERIFY(out.blits.back().empty());
            QCOMPARE(model->has_selection(), false);
            QCOMPARE(model->shown(), false);
            model->set_shown(true); // nothing to show
            QCOMPARE(model->shown(), false);
        }

        void unselectable_resources_are_ignored()
        {
            sent out;
            const auto model = make_model(out);
            model->set_information(information());
            for (const char* const name :
                 { "main/ldr_color", "main/taa_history_current", "screenshot/gbuffer_normal", "gbuffer_normal", "" })
            {
                model->selectResource(name);
            }
            QVERIFY(out.blits.empty());
            QCOMPARE(model->has_selection(), false);
        }

        void the_inspector_follows_the_selection()
        {
            sent out;
            const auto model = make_model(out);
            model->set_information(information());

            model->inspect(10.0, 20.0); // nothing shown
            QVERIFY(out.inspections.empty());

            model->selectResource("main/gbuffer_normal");
            model->inspect(10.7, 20.2);
            QCOMPARE(out.inspections.size(), std::size_t{ 1 });
            QCOMPARE(out.inspections.back().x, 10u);
            QCOMPARE(out.inspections.back().y, 20u);
            QCOMPARE(out.inspections.back().selection, 0u);

            QSignalSpy changed{ model.get(), &render_debug_model::inspected_changed };
            model->add_inspections({ inspected("main/gbuffer_normal", { 0.5f, 0.25f, 0.0f, 1.0f }) });
            QCOMPARE(changed.count(), 1);
            QCOMPARE(model->inspected_value(), QStringLiteral("texel (3, 4): 0.5000 0.2500 0.0000 1.0000"));

            // A result for an earlier selection is dropped
            model->add_inspections({ inspected("main/depth", { 0.1f, 2.0f, 0.0f, 0.0f }) });
            QCOMPARE(changed.count(), 1);

            model->selectResource("main/depth");
            QVERIFY(model->inspected_value().isEmpty());
            model->add_inspections({ inspected("main/depth", { 0.1f, 2.0f, 0.0f, 0.0f }) });
            QCOMPARE(model->inspected_value(), QStringLiteral("texel (3, 4): depth 0.1000, linear 2.0000 m"));

            model->selectResource("main/cascade_index");
            model->add_inspections({ inspected("main/cascade_index", { 2.0f, 0.0f, 0.0f, 1.0f }, { 2, 0, 0, 1 }) });
            QCOMPARE(model->inspected_value(), QStringLiteral("texel (3, 4): 2 0 0 1"));

            model->selectResource("main/cluster_lights");
            model->add_inspections({ inspected("main/cluster_lights", { 12.5f, 0.0f, 0.0f, 0.0f }, { 40, 3, 1, 77 }) });
            QCOMPARE(
                model->inspected_value(),
                QStringLiteral("texel (3, 4): depth 12.5000 m, cluster 77: 3 lights from 40, 1 dropped"));

            rendering::inspector_result outside{ .view = "main", .resource = "main/cluster_lights" };
            model->add_inspections({ outside });
            QCOMPARE(model->inspected_value(), QStringLiteral("outside the debug view"));
        }

        void render_options_send_each_change()
        {
            rendering::render_settings initial;
            initial.ao.intensity = 0.75f;
            std::vector<rendering::render_options> sent_options;
            render_options_model model{ initial,
                                        [&](const rendering::render_options& options)
                                        { sent_options.push_back(options); } };
            QSignalSpy changed{ &model, &render_options_model::options_changed };

            QVERIFY(model.ambient_occlusion());
            model.set_ambient_occlusion(false);
            QCOMPARE(sent_options.back().ao.intensity, 0.0f);
            model.set_ambient_occlusion(true);
            QCOMPARE(sent_options.back().ao.intensity, 0.75f); // the configured intensity comes back

            model.set_taa(false);
            QCOMPARE(sent_options.back().taa, false);
            model.set_shadows(false);
            QCOMPARE(sent_options.back().shadows, false);
            model.set_tonemapper(1);
            QCOMPARE(sent_options.back().tonemapper, rendering::tonemap_operator::agx);
            model.set_automatic_exposure(false);
            QCOMPARE(sent_options.back().exposure.mode, rendering::exposure_mode::manual);
            model.set_ev100(14.5);
            QCOMPARE(sent_options.back().exposure.ev100, 14.5f);
            model.set_ev100(100.0);
            QCOMPARE(sent_options.back().exposure.ev100, 20.0f);
            QCOMPARE(changed.count(), 8);

            // Unchanged or invalid values send nothing
            model.set_taa(false);
            model.set_tonemapper(7);
            model.set_ev100(20.0);
            QCOMPARE(sent_options.size(), std::size_t{ 8 });

            // The choices go back into the `render` section (12 §8), the AO intensity staying the configured one
            rendering::render_settings saved = initial;
            model.set_ambient_occlusion(false);
            model.apply_to(saved);
            QCOMPARE(saved.ao.enabled, false);
            QCOMPARE(saved.ao.intensity, 0.75f);
            QCOMPARE(saved.taa.enabled, false);
            QCOMPARE(saved.shadows.enabled, false);
            QCOMPARE(saved.tonemapper, rendering::tonemap_operator::agx);
            QCOMPARE(saved.exposure.mode, rendering::exposure_mode::manual);
            QCOMPARE(saved.exposure.ev100, 20.0f);

            // ... and start the next run: AO off, coming back at the configured intensity
            render_options_model restored{ saved, {} };
            QCOMPARE(restored.ambient_occlusion(), false);
            QCOMPARE(restored.options().ao.intensity, 0.0f);
            QCOMPARE(restored.shadows(), false);
            QCOMPARE(restored.options(), model.options());
            restored.set_ambient_occlusion(true);
            QCOMPARE(restored.options().ao.intensity, 0.75f);

            // Without a configured intensity, AO comes back at 1
            initial.ao.intensity = 0.0f;
            render_options_model off{ initial, {} };
            QCOMPARE(off.ambient_occlusion(), false);
            off.set_ambient_occlusion(true);
            QCOMPARE(off.options().ao.intensity, 1.0f);
        }
    };
} // namespace

namespace avis::visualizer_ui_tests
{
    std::unique_ptr<QObject> make_render_debug_model_test()
    {
        return std::make_unique<render_debug_model_test>();
    }
} // namespace avis::visualizer_ui_tests

#include "test_render_debug_model.moc"
