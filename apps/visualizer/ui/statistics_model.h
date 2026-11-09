#ifndef AVIS_VISUALIZER_UI_STATISTICS_MODEL_H
#define AVIS_VISUALIZER_UI_STATISTICS_MODEL_H

// The statistics overlay's text (docs/design/12-visualizer.md §6, Render menu; 08 §8.5): the scene statistics the
// simulation thread posts at 2 Hz, the representation's reduction level that comes with them (12 §9.1), and the
// renderer's GPU timings from the frame loop's debug information (about 4 Hz). GUI thread only.

#include "rendering/frame_loop.h"
#include "representation/scene_representation.h"

#include "avis/scene/statistics.h"

#include <QObject>
#include <QString>

namespace avis::visualizer::ui
{
    // The overlay's sections, one line each
    QString format_scene_statistics(const scene::scene_statistics& statistics);
    QString format_reduction(const representation::representation_statistics& statistics);
    QString format_gpu_timings(const rendering::frame_debug_information& information);

    class statistics_model final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(QString scene READ scene NOTIFY scene_changed)
        Q_PROPERTY(QString representation READ representation NOTIFY scene_changed)
        Q_PROPERTY(QString gpu READ gpu NOTIFY gpu_changed)

    public:
        explicit statistics_model(QObject* parent = nullptr);

        void set_scene(
            const scene::scene_statistics& statistics, const representation::representation_statistics& representation);
        void set_frame(const rendering::frame_debug_information& information);

        QString scene() const
        {
            return scene_;
        }

        QString representation() const
        {
            return representation_;
        }

        QString gpu() const
        {
            return gpu_;
        }

    Q_SIGNALS:
        void scene_changed();
        void gpu_changed();

    private:
        QString scene_;
        QString representation_;
        QString gpu_;
    };
} // namespace avis::visualizer::ui

#endif
