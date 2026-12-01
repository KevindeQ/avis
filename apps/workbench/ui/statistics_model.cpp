#include "ui/statistics_model.h"

#include <QStringList>

#include <algorithm>
#include <vector>

namespace avis::workbench::ui
{
    namespace
    {
        QString megabytes(const std::uint64_t bytes)
        {
            return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MB");
        }

        QString milliseconds(const double value)
        {
            return QString::number(value, 'f', 2) + QStringLiteral(" ms");
        }

        // The passes shown under the frame's total, slowest first
        constexpr std::size_t shown_passes = 6;
    } // namespace

    QString format_scene_statistics(const scene::scene_statistics& statistics)
    {
        const auto category = [&](const scene::entity_category value)
        { return statistics.entities_per_category[static_cast<std::size_t>(value)]; };

        QStringList lines;
        lines << QStringLiteral("step %1").arg(statistics.step);
        lines << QStringLiteral("entities %1   nodes %2").arg(statistics.entities).arg(statistics.nodes);
        lines << QStringLiteral(
                     "  vehicles %1  actors %2  sensors %3  objects %4  geometry %5  routes %6  tiles %7  groups %8  "
                     "helpers %9")
                     .arg(category(scene::entity_category::vehicle))
                     .arg(category(scene::entity_category::actor))
                     .arg(category(scene::entity_category::sensor))
                     .arg(category(scene::entity_category::object))
                     .arg(category(scene::entity_category::geometry))
                     .arg(category(scene::entity_category::route))
                     .arg(category(scene::entity_category::world_tile))
                     .arg(category(scene::entity_category::group))
                     .arg(category(scene::entity_category::helper));
        lines << QStringLiteral("instances %1   lights %2").arg(statistics.instances).arg(statistics.lights);
        lines << QStringLiteral("meshes %1   materials %2   textures %3")
                     .arg(statistics.meshes)
                     .arg(statistics.materials)
                     .arg(statistics.textures);
        lines << QStringLiteral("geometry %1 current, %2 retained")
                     .arg(megabytes(statistics.current_geometry_bytes), megabytes(statistics.retained_geometry_bytes));
        lines << QStringLiteral("labels %1   trails %2 (%3 samples)")
                     .arg(statistics.labels)
                     .arg(statistics.trails)
                     .arg(statistics.trail_samples);
        lines << QStringLiteral("transforms %1   snapshot %2")
                     .arg(
                         milliseconds(statistics.transform_update_milliseconds),
                         milliseconds(statistics.snapshot_build_milliseconds));
        return lines.join(QLatin1Char('\n'));
    }

    QString format_reduction(const representation::representation_statistics& statistics)
    {
        const representation::geometry_reduction& reduction = statistics.geometry;
        QStringList lines;
        lines << QStringLiteral("geometry budget %1 of %2")
                     .arg(megabytes(reduction.used_bytes), megabytes(reduction.budget_bytes));
        if (!reduction.reduced())
        {
            lines << QStringLiteral("reduction: none");
            return lines.join(QLatin1Char('\n'));
        }
        QStringList steps;
        if (reduction.sweeps_dropped != 0)
        {
            steps << QStringLiteral("%1 sweeps dropped").arg(reduction.sweeps_dropped);
        }
        if (reduction.prefix_fraction < 1.0f)
        {
            steps << QStringLiteral("progressive meshes at %1%")
                         .arg(QString::number(100.0 * reduction.prefix_fraction, 'f', 0));
        }
        if (reduction.skipped != 0)
        {
            steps << QStringLiteral("%1 meshes skipped").arg(reduction.skipped);
        }
        lines << QStringLiteral("reduction: ") + steps.join(QStringLiteral(", "));
        return lines.join(QLatin1Char('\n'));
    }

    QString format_gpu_timings(const rendering::frame_debug_information& information)
    {
        std::vector<const rendering::frame_pass_information*> timed;
        double total = 0.0;
        for (const rendering::frame_pass_information& pass : information.passes)
        {
            if (!pass.culled && pass.gpu_milliseconds)
            {
                timed.push_back(&pass);
                total += *pass.gpu_milliseconds;
            }
        }

        QStringList lines;
        const rendering::frame_loop_statistics& loop = information.loop;
        lines << QStringLiteral("frames %1   skipped %2   failed %3")
                     .arg(loop.frames_rendered)
                     .arg(loop.frames_skipped)
                     .arg(loop.frames_failed);
        if (timed.empty())
        {
            lines << QStringLiteral("GPU: no timings yet");
            return lines.join(QLatin1Char('\n'));
        }

        lines << QStringLiteral("GPU %1 in %2 passes").arg(milliseconds(total)).arg(timed.size());
        std::ranges::stable_sort(
            timed,
            std::ranges::greater{},
            [](const rendering::frame_pass_information* pass) { return *pass->gpu_milliseconds; });
        for (std::size_t index = 0; index < std::min(shown_passes, timed.size()); ++index)
        {
            lines << QStringLiteral("  %1  %2")
                         .arg(
                             milliseconds(*timed[index]->gpu_milliseconds), QString::fromStdString(timed[index]->name));
        }
        return lines.join(QLatin1Char('\n'));
    }

    statistics_model::statistics_model(QObject* const parent) : QObject(parent)
    {
        set_scene({}, {});
        set_frame({});
    }

    void statistics_model::set_scene(
        const scene::scene_statistics& statistics, const representation::representation_statistics& representation)
    {
        scene_ = format_scene_statistics(statistics);
        representation_ = format_reduction(representation);
        Q_EMIT scene_changed();
    }

    void statistics_model::set_frame(const rendering::frame_debug_information& information)
    {
        gpu_ = format_gpu_timings(information);
        Q_EMIT gpu_changed();
    }
} // namespace avis::workbench::ui
