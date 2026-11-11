#ifndef AVIS_VISUALIZER_UI_RENDER_DEBUG_MODEL_H
#define AVIS_VISUALIZER_UI_RENDER_DEBUG_MODEL_H

// The Render Debug panel (docs/design/12-visualizer.md §6, 11 §11): the last frame's render graph, its passes (queue,
// GPU time, culled) and resources (qualified name, format, size, aliased), the transient memory, the debug blit of a
// selected resource and the pixel inspector. The frame loop's debug information arrives about 4 Hz through
// ui::renderer_bridge; the selection goes back as frame_loop::set_debug_blits, the inspector's cursor as
// frame_loop::request_inspection, both latest-value state (12 §4). GUI thread only.

#include "rendering/debug_blit.h"
#include "rendering/frame_loop.h"
#include "rendering/view.h"

#include "avis/rhi/formats.h"

#include <QAbstractListModel>
#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::visualizer::ui
{
    // How a resource of the view is first shown when it's selected; none for one the debug blit can't show
    // (ldr_color, which it draws into, the histories, most buffers)
    struct debug_resource_defaults
    {
        rendering::debug_blit_mode mode = rendering::debug_blit_mode::raw;
        float range_minimum = 0.0f;
        float range_maximum = 1.0f;
    };

    std::optional<debug_resource_defaults> debug_defaults(std::string_view name_in_view) noexcept;

    // "12.5 MB", "640 KB", "512 B"
    QString format_bytes(std::uint64_t bytes);

    // The queue's name and its colour in the pass list: graphics blue, compute orange, copy green
    QString queue_name(rhi::queue_type queue);
    QColor queue_colour(rhi::queue_type queue);

    // A resource's size: "1920 × 1080", "1920 × 1080 × 4, 11 mips", or a buffer's bytes
    QString resource_size_text(const rendering::frame_resource_information& resource);

    // The transient memory line: the heap, the resources in it, aliased and not, and what aliasing saves
    QString format_memory(const rendering::frame_debug_information& information);

    // What the inspector read (debug_blit.h, inspected_value), as the panel shows it: the texel, then by the resource's
    // kind the RGBA value, the integer channels, the stored and linear depth, or the cluster's lights
    QString format_inspected_value(
        std::string_view name_in_view, rhi::format format, const rendering::inspector_result& result);

    // The passes of the last frame, in declaration order
    class render_pass_model final : public QAbstractListModel
    {
        Q_OBJECT

    public:
        enum roles : int
        {
            name_role = Qt::UserRole + 1, // qualified: "main/gbuffer"
            queue_role, // "graphics", "compute", "copy"
            queue_colour_role, // QColor
            gpu_role, // "0.42 ms", or "" without a timing
            culled_role, // bool
        };

        explicit render_pass_model(QObject* parent = nullptr);

        // Rows with the same names keep their identity (dataChanged); anything else resets
        void set_passes(const std::vector<rendering::frame_pass_information>& passes);

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    private:
        std::vector<rendering::frame_pass_information> passes_;
    };

    // The resources of the last frame, in creation order
    class render_resource_model final : public QAbstractListModel
    {
        Q_OBJECT

    public:
        enum roles : int
        {
            name_role = Qt::UserRole + 1, // qualified: "main/gbuffer_normal"
            kind_role, // "texture", "buffer"
            format_role, // "rg16_unorm", or "" for a buffer
            size_role, // resource_size_text
            aliased_role, // bool
            imported_role, // bool
            selectable_role, // the debug blit can show it (debug_defaults)
            selected_role, // it is the panel's selection
        };

        // `view_name` qualifies the names the debug blit can show
        explicit render_resource_model(std::string view_name, QObject* parent = nullptr);

        void set_resources(const std::vector<rendering::frame_resource_information>& resources);
        void set_selected(const QString& name);

        // The row of `name`, or none
        const rendering::frame_resource_information* find(const QString& name) const;

        // The resource's name in the view (after "main/"), or none for another view's
        std::optional<std::string_view> name_in_view(std::string_view qualified) const noexcept;

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    private:
        std::string view_name_;
        std::vector<rendering::frame_resource_information> resources_;
        QString selected_;
    };

    class render_debug_model final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(QObject* passes READ passes CONSTANT)
        Q_PROPERTY(QObject* resources READ resources CONSTANT)
        // The transient memory (aliased vs not) and the frame's totals
        Q_PROPERTY(QString memory READ memory NOTIFY information_changed)
        Q_PROPERTY(QString summary READ summary NOTIFY information_changed)
        // The debug blit's names, in debug_blit_mode order, for the mode box
        Q_PROPERTY(QStringList modes READ modes CONSTANT)

        // The selection (11 §11): its resource ("" for none) and how it is shown
        Q_PROPERTY(QString selectedResource READ selected_resource NOTIFY selection_changed)
        Q_PROPERTY(bool hasSelection READ has_selection NOTIFY selection_changed)
        // Render → Debug View: whether the selection is drawn; a selection made turns it on
        Q_PROPERTY(bool shown READ shown WRITE set_shown NOTIFY selection_changed)
        Q_PROPERTY(int mode READ mode WRITE set_mode NOTIFY selection_changed)
        Q_PROPERTY(int channels READ channels WRITE set_channels NOTIFY selection_changed) // debug_channel_* bits
        Q_PROPERTY(double rangeMinimum READ range_minimum WRITE set_range_minimum NOTIFY selection_changed)
        Q_PROPERTY(double rangeMaximum READ range_maximum WRITE set_range_maximum NOTIFY selection_changed)
        Q_PROPERTY(int mip READ mip WRITE set_mip NOTIFY selection_changed)
        Q_PROPERTY(int slice READ slice WRITE set_slice NOTIFY selection_changed)
        // The selected resource's mips and slices, 1 when it isn't in the last frame
        Q_PROPERTY(int mipCount READ mip_count NOTIFY selection_changed)
        Q_PROPERTY(int sliceCount READ slice_count NOTIFY selection_changed)
        Q_PROPERTY(bool pictureInPicture READ picture_in_picture WRITE set_picture_in_picture NOTIFY selection_changed)
        Q_PROPERTY(int corner READ corner WRITE set_corner NOTIFY selection_changed) // view_corner
        Q_PROPERTY(double scale READ scale WRITE set_scale NOTIFY selection_changed)

        // The pixel inspector's last value, "" before one arrives
        Q_PROPERTY(QString inspectedValue READ inspected_value NOTIFY inspected_changed)

    public:
        using blits_sink = std::function<void(std::vector<rendering::debug_selection>)>;
        using inspection_sink = std::function<void(rendering::inspector_request)>;

        // `send_blits` gets the view's debug blits whenever the selection changes (frame_loop::set_debug_blits),
        // `send_inspection` the inspector's cursor (frame_loop::request_inspection). `view_name` is the main view's.
        render_debug_model(
            blits_sink send_blits,
            inspection_sink send_inspection,
            std::string view_name = "main",
            QObject* parent = nullptr);

        // ---- the frame loop, through the bridge ----
        void set_information(const rendering::frame_debug_information& information);
        // The main view's results, oldest first; the last one with a value or for the selection is shown
        void add_inspections(const std::vector<rendering::inspector_result>& results);

        // What is sent: the selection when it is shown, none otherwise
        std::optional<rendering::debug_selection> selection() const;

        // ---- QML ----

        // Selects a resource with its defaults (debug_defaults), and shows it; an unselectable name does nothing.
        // Selecting the selected resource keeps its settings.
        Q_INVOKABLE void selectResource(const QString& name);
        Q_INVOKABLE void clearSelection();
        // Alt + hover: the cursor, in the viewport's device pixels from its top-left corner. Nothing without a shown
        // selection.
        Q_INVOKABLE void inspect(double x, double y);

        QObject* passes() noexcept
        {
            return &passes_;
        }

        QObject* resources() noexcept
        {
            return &resources_;
        }

        QString memory() const
        {
            return memory_;
        }

        QString summary() const
        {
            return summary_;
        }

        static QStringList modes();

        QString selected_resource() const
        {
            return selected_;
        }

        bool has_selection() const noexcept
        {
            return !selected_.isEmpty();
        }

        bool shown() const noexcept
        {
            return shown_;
        }

        void set_shown(bool shown);

        int mode() const noexcept
        {
            return static_cast<int>(selection_.mode);
        }

        void set_mode(int mode);

        int channels() const noexcept
        {
            return selection_.channels;
        }

        void set_channels(int channels);

        double range_minimum() const noexcept
        {
            return selection_.range_minimum;
        }

        void set_range_minimum(double value);

        double range_maximum() const noexcept
        {
            return selection_.range_maximum;
        }

        void set_range_maximum(double value);

        int mip() const noexcept
        {
            return static_cast<int>(selection_.mip);
        }

        void set_mip(int mip);

        int slice() const noexcept
        {
            return static_cast<int>(selection_.slice);
        }

        void set_slice(int slice);

        int mip_count() const;
        int slice_count() const;

        bool picture_in_picture() const noexcept
        {
            return selection_.picture_in_picture.has_value();
        }

        void set_picture_in_picture(bool enabled);

        int corner() const noexcept
        {
            return static_cast<int>(corner_);
        }

        void set_corner(int corner);

        double scale() const noexcept
        {
            return scale_;
        }

        void set_scale(double scale);

        QString inspected_value() const
        {
            return inspected_;
        }

    Q_SIGNALS:
        void information_changed();
        void selection_changed();
        void inspected_changed();

    private:
        // Sends the blits and announces the change
        void changed();

        blits_sink send_blits_;
        inspection_sink send_inspection_;
        std::string view_name_;
        render_pass_model passes_;
        render_resource_model resources_;
        QString memory_;
        QString summary_;

        QString selected_; // qualified
        bool shown_ = false;
        rendering::debug_selection selection_; // its resource is selected_
        rendering::view_corner corner_ = rendering::view_corner::bottom_right; // kept while fullscreen
        double scale_ = 0.25;
        QString inspected_;
    };
} // namespace avis::visualizer::ui

#endif
