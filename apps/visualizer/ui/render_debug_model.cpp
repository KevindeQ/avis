#include "ui/render_debug_model.h"

#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace avis::visualizer::ui
{
    namespace
    {
        using rendering::debug_blit_mode;

        struct named_defaults
        {
            std::string_view name;
            debug_resource_defaults defaults;
        };

        // The view's resources the debug blit shows (scene_renderer's debug resources, and cluster_lights), with a
        // first way to show each. Depths in metres, velocity in texels, cluster lights as a count.
        constexpr std::array selectable_resources{
            named_defaults{ "depth", { debug_blit_mode::depth_linear, 0.0f, 200.0f } },
            named_defaults{ "linear_depth", { debug_blit_mode::depth_linear, 0.0f, 200.0f } },
            named_defaults{ "depth_mips", { debug_blit_mode::depth_linear, 0.0f, 200.0f } },
            named_defaults{ "gbuffer_albedo", { debug_blit_mode::raw, 0.0f, 1.0f } },
            named_defaults{ "gbuffer_normal", { debug_blit_mode::normal_octahedral, 0.0f, 1.0f } },
            named_defaults{ "gbuffer_material", { debug_blit_mode::raw, 0.0f, 1.0f } },
            named_defaults{ "gbuffer_emissive", { debug_blit_mode::luminance_heat, 0.0f, 10.0f } },
            named_defaults{ "velocity", { debug_blit_mode::velocity, 0.0f, 16.0f } },
            named_defaults{ "ao_raw", { debug_blit_mode::ao, 0.0f, 1.0f } },
            named_defaults{ "ao_edges", { debug_blit_mode::ao, 0.0f, 1.0f } },
            named_defaults{ "ao", { debug_blit_mode::ao, 0.0f, 1.0f } },
            named_defaults{ "hdr_color", { debug_blit_mode::luminance_heat, 0.0f, 10.0f } },
            named_defaults{ "reactive_mask", { debug_blit_mode::raw, 0.0f, 1.0f } },
            named_defaults{ "taa_output", { debug_blit_mode::luminance_heat, 0.0f, 10.0f } },
            named_defaults{ "cascade_index", { debug_blit_mode::cascade_index, 0.0f, 1.0f } },
            named_defaults{ "selection_mask", { debug_blit_mode::raw, 0.0f, 1.0f } },
            named_defaults{ "picking_id", { debug_blit_mode::raw, 0.0f, 65535.0f } },
            named_defaults{ "shadow_map", { debug_blit_mode::raw, 0.0f, 1.0f } },
            named_defaults{ "cluster_lights", { debug_blit_mode::cluster_light_count, 0.0f, 32.0f } },
        };

        constexpr std::array mode_names{
            "raw",           "depth_linear",        "normal_octahedral", "velocity",   "ao",
            "cascade_index", "cluster_light_count", "luminance_heat",    "alpha_only",
        };

        constexpr int mode_count = static_cast<int>(mode_names.size());

        QString number(const float value)
        {
            return QString::number(value, 'f', 4);
        }

        bool integer_format(const rhi::format format)
        {
            return rhi::to_string(format).find("_uint") != std::string_view::npos;
        }

        QString qualified_text(const std::string& name)
        {
            return QString::fromStdString(name);
        }
    } // namespace

    std::optional<debug_resource_defaults> debug_defaults(const std::string_view name_in_view) noexcept
    {
        const auto found = std::ranges::find(selectable_resources, name_in_view, &named_defaults::name);
        if (found == selectable_resources.end())
        {
            return std::nullopt;
        }
        return found->defaults;
    }

    QString format_bytes(const std::uint64_t bytes)
    {
        constexpr double kilobyte = 1024.0;
        constexpr double megabyte = 1024.0 * 1024.0;
        if (bytes >= 1024 * 1024)
        {
            return QString::number(static_cast<double>(bytes) / megabyte, 'f', 1) + QStringLiteral(" MB");
        }
        if (bytes >= 1024)
        {
            return QString::number(static_cast<double>(bytes) / kilobyte, 'f', 1) + QStringLiteral(" KB");
        }
        return QString::number(bytes) + QStringLiteral(" B");
    }

    QString queue_name(const rhi::queue_type queue)
    {
        switch (queue)
        {
        case rhi::queue_type::graphics:
            return QStringLiteral("graphics");
        case rhi::queue_type::compute:
            return QStringLiteral("compute");
        case rhi::queue_type::copy:
            return QStringLiteral("copy");
        }
        return QStringLiteral("unknown");
    }

    QColor queue_colour(const rhi::queue_type queue)
    {
        switch (queue)
        {
        case rhi::queue_type::graphics:
            return QColor{ 0x3d, 0x7e, 0xdb };
        case rhi::queue_type::compute:
            return QColor{ 0xe0, 0x8a, 0x1e };
        case rhi::queue_type::copy:
            return QColor{ 0x3a, 0xa8, 0x5a };
        }
        return QColor{ Qt::gray };
    }

    QString resource_size_text(const rendering::frame_resource_information& resource)
    {
        if (!resource.is_texture)
        {
            return format_bytes(resource.buffer.size);
        }
        const graphics::texture_description& texture = resource.texture;
        QString text = QStringLiteral("%1 × %2").arg(texture.size.width).arg(texture.size.height);
        if (texture.depth_or_layers > 1)
        {
            text += QStringLiteral(" × %1").arg(texture.depth_or_layers);
        }
        if (texture.mip_levels != 1)
        {
            text += texture.mip_levels == 0 ? QStringLiteral(", full mip chain") :
                                              QStringLiteral(", %1 mips").arg(texture.mip_levels);
        }
        return text;
    }

    QString format_memory(const rendering::frame_debug_information& information)
    {
        const std::uint64_t resources = information.aliased_bytes + information.non_aliased_bytes;
        QString text = QStringLiteral("transient heap %1 for %2 of resources: %3 aliased, %4 not aliased")
                           .arg(
                               format_bytes(information.transient_heap_size),
                               format_bytes(resources),
                               format_bytes(information.aliased_bytes),
                               format_bytes(information.non_aliased_bytes));
        if (resources > information.transient_heap_size && resources > 0)
        {
            const double saved = 100.0 * static_cast<double>(resources - information.transient_heap_size) /
                                 static_cast<double>(resources);
            text += QStringLiteral(" (aliasing saves %1%)").arg(QString::number(saved, 'f', 0));
        }
        return text;
    }

    QString format_inspected_value(
        const std::string_view name_in_view, const rhi::format format, const rendering::inspector_result& result)
    {
        if (!result.value)
        {
            return QStringLiteral("outside the debug view");
        }
        const rendering::inspected_value& inspected = *result.value;
        const QString texel = QStringLiteral("texel (%1, %2)").arg(inspected.texel.x).arg(inspected.texel.y);
        if (name_in_view == "cluster_lights")
        {
            return texel + QStringLiteral(": depth %1 m, cluster %2: %3 lights from %4, %5 dropped")
                               .arg(number(inspected.value[0]))
                               .arg(inspected.bits[3])
                               .arg(inspected.bits[1])
                               .arg(inspected.bits[0])
                               .arg(inspected.bits[2]);
        }
        if (rhi::traits(format).depth)
        {
            return texel + QStringLiteral(": depth %1, linear %2 m")
                               .arg(number(inspected.value[0]), number(inspected.value[1]));
        }
        if (integer_format(format))
        {
            return texel + QStringLiteral(": %1 %2 %3 %4")
                               .arg(inspected.bits[0])
                               .arg(inspected.bits[1])
                               .arg(inspected.bits[2])
                               .arg(inspected.bits[3]);
        }
        return texel + QStringLiteral(": %1 %2 %3 %4")
                           .arg(
                               number(inspected.value[0]),
                               number(inspected.value[1]),
                               number(inspected.value[2]),
                               number(inspected.value[3]));
    }

    // ---- render_pass_model ----

    render_pass_model::render_pass_model(QObject* const parent) : QAbstractListModel(parent) {}

    void render_pass_model::set_passes(const std::vector<rendering::frame_pass_information>& passes)
    {
        const bool same_rows = std::ranges::equal(
            passes, passes_, {}, &rendering::frame_pass_information::name, &rendering::frame_pass_information::name);
        if (!same_rows)
        {
            beginResetModel();
            passes_ = passes;
            endResetModel();
            return;
        }
        passes_ = passes;
        if (!passes_.empty())
        {
            Q_EMIT dataChanged(index(0), index(static_cast<int>(passes_.size()) - 1));
        }
    }

    int render_pass_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(passes_.size());
    }

    QVariant render_pass_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        {
            return {};
        }
        const rendering::frame_pass_information& pass = passes_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
        case name_role:
            return qualified_text(pass.name);
        case queue_role:
            return queue_name(pass.queue);
        case queue_colour_role:
            return queue_colour(pass.queue);
        case gpu_role:
            return pass.gpu_milliseconds && !pass.culled ?
                       QString::number(*pass.gpu_milliseconds, 'f', 3) + QStringLiteral(" ms") :
                       QString{};
        case culled_role:
            return pass.culled;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> render_pass_model::roleNames() const
    {
        return {
            { name_role, "name" }, { queue_role, "queue" },   { queue_colour_role, "queueColor" },
            { gpu_role, "gpu" },   { culled_role, "culled" },
        };
    }

    // ---- render_resource_model ----

    render_resource_model::render_resource_model(std::string view_name, QObject* const parent) :
        QAbstractListModel(parent),
        view_name_{ std::move(view_name) }
    {}

    void render_resource_model::set_resources(const std::vector<rendering::frame_resource_information>& resources)
    {
        const bool same_rows = std::ranges::equal(
            resources,
            resources_,
            {},
            &rendering::frame_resource_information::name,
            &rendering::frame_resource_information::name);
        if (!same_rows)
        {
            beginResetModel();
            resources_ = resources;
            endResetModel();
            return;
        }
        resources_ = resources;
        if (!resources_.empty())
        {
            Q_EMIT dataChanged(index(0), index(static_cast<int>(resources_.size()) - 1));
        }
    }

    void render_resource_model::set_selected(const QString& name)
    {
        if (name == selected_)
        {
            return;
        }
        selected_ = name;
        if (!resources_.empty())
        {
            Q_EMIT dataChanged(index(0), index(static_cast<int>(resources_.size()) - 1), { selected_role });
        }
    }

    const rendering::frame_resource_information* render_resource_model::find(const QString& name) const
    {
        const std::string wanted = name.toStdString();
        const auto found = std::ranges::find(resources_, wanted, &rendering::frame_resource_information::name);
        return found != resources_.end() ? &*found : nullptr;
    }

    std::optional<std::string_view> render_resource_model::name_in_view(const std::string_view qualified) const noexcept
    {
        // Only the view's own: a name without a view is another graph scope's (the environment bake, the mips)
        if (qualified.size() <= view_name_.size() + 1 || !qualified.starts_with(view_name_) ||
            qualified[view_name_.size()] != '/')
        {
            return std::nullopt;
        }
        return qualified.substr(view_name_.size() + 1);
    }

    int render_resource_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(resources_.size());
    }

    QVariant render_resource_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        {
            return {};
        }
        const rendering::frame_resource_information& resource = resources_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
        case name_role:
            return qualified_text(resource.name);
        case kind_role:
            return resource.is_texture ? QStringLiteral("texture") : QStringLiteral("buffer");
        case format_role:
            return resource.is_texture ? QString::fromUtf8(rhi::to_string(resource.texture.format)) : QString{};
        case size_role:
            return resource_size_text(resource);
        case aliased_role:
            return resource.aliased;
        case imported_role:
            return resource.imported;
        case selectable_role:
            {
                const std::optional<std::string_view> name = name_in_view(resource.name);
                return name.has_value() && debug_defaults(*name).has_value();
            }
        case selected_role:
            return !selected_.isEmpty() && qualified_text(resource.name) == selected_;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> render_resource_model::roleNames() const
    {
        return {
            { name_role, "name" },
            { kind_role, "kind" },
            { format_role, "format" },
            { size_role, "size" },
            { aliased_role, "aliased" },
            { imported_role, "imported" },
            { selectable_role, "selectable" },
            { selected_role, "selected" },
        };
    }

    // ---- render_debug_model ----

    render_debug_model::render_debug_model(
        blits_sink send_blits, inspection_sink send_inspection, std::string view_name, QObject* const parent) :
        QObject(parent),
        send_blits_{ std::move(send_blits) },
        send_inspection_{ std::move(send_inspection) },
        view_name_{ view_name },
        resources_{ std::move(view_name) }
    {
        set_information({});
    }

    void render_debug_model::set_information(const rendering::frame_debug_information& information)
    {
        passes_.set_passes(information.passes);
        resources_.set_resources(information.resources);
        memory_ = format_memory(information);

        const std::size_t culled = static_cast<std::size_t>(
            std::ranges::count_if(information.passes, &rendering::frame_pass_information::culled));
        summary_ = QStringLiteral("frame %1: %2 passes (%3 culled), %4 resources")
                       .arg(information.renderer.last_frame_index)
                       .arg(information.passes.size())
                       .arg(culled)
                       .arg(information.resources.size());
        if (information.renderer.gpu_milliseconds)
        {
            summary_ +=
                QStringLiteral(", GPU %1 ms").arg(QString::number(*information.renderer.gpu_milliseconds, 'f', 2));
        }
        Q_EMIT information_changed();
        // The mips and slices of the selection may have changed with the frame
        if (has_selection())
        {
            Q_EMIT selection_changed();
        }
    }

    void render_debug_model::add_inspections(const std::vector<rendering::inspector_result>& results)
    {
        for (const rendering::inspector_result& result : results)
        {
            if (result.view != view_name_ || QString::fromStdString(result.resource) != selected_)
            {
                continue; // a late result for an earlier selection
            }
            const std::optional<std::string_view> name = resources_.name_in_view(result.resource);
            const rendering::frame_resource_information* const resource = resources_.find(selected_);
            const rhi::format format =
                resource != nullptr && resource->is_texture ? resource->texture.format : rhi::format::rgba32_float;
            inspected_ = format_inspected_value(name.value_or(std::string_view{}), format, result);
            Q_EMIT inspected_changed();
        }
    }

    std::optional<rendering::debug_selection> render_debug_model::selection() const
    {
        if (!shown_ || selected_.isEmpty())
        {
            return std::nullopt;
        }
        return selection_;
    }

    void render_debug_model::changed()
    {
        resources_.set_selected(selected_);
        if (send_blits_)
        {
            std::vector<rendering::debug_selection> blits;
            if (std::optional<rendering::debug_selection> shown = selection(); shown)
            {
                blits.push_back(std::move(*shown));
            }
            send_blits_(std::move(blits));
        }
        Q_EMIT selection_changed();
    }

    void render_debug_model::selectResource(const QString& name)
    {
        if (name.isEmpty())
        {
            return;
        }
        if (name == selected_)
        {
            if (!shown_)
            {
                shown_ = true;
                changed();
            }
            return;
        }
        const std::string qualified = name.toStdString();
        const std::optional<std::string_view> in_view = resources_.name_in_view(qualified);
        const std::optional<debug_resource_defaults> defaults =
            in_view ? debug_defaults(*in_view) : std::optional<debug_resource_defaults>{};
        if (!defaults)
        {
            return;
        }
        selected_ = name;
        shown_ = true;
        selection_.resource = qualified;
        selection_.mode = defaults->mode;
        selection_.range_minimum = defaults->range_minimum;
        selection_.range_maximum = defaults->range_maximum;
        selection_.channels = rendering::debug_channels_all;
        selection_.mip = 0;
        selection_.slice = 0;
        if (!inspected_.isEmpty())
        {
            inspected_.clear();
            Q_EMIT inspected_changed();
        }
        changed();
    }

    void render_debug_model::clearSelection()
    {
        if (selected_.isEmpty())
        {
            return;
        }
        selected_.clear();
        shown_ = false;
        selection_.resource.clear();
        if (!inspected_.isEmpty())
        {
            inspected_.clear();
            Q_EMIT inspected_changed();
        }
        changed();
    }

    void render_debug_model::inspect(const double x, const double y)
    {
        if (!selection() || !send_inspection_ || x < 0.0 || y < 0.0)
        {
            return;
        }
        send_inspection_(
            rendering::inspector_request{ .x = static_cast<std::uint32_t>(std::floor(x)),
                                          .y = static_cast<std::uint32_t>(std::floor(y)),
                                          .selection = 0 });
    }

    QStringList render_debug_model::modes()
    {
        QStringList names;
        for (const char* const name : mode_names)
        {
            names << QString::fromLatin1(name);
        }
        return names;
    }

    void render_debug_model::set_shown(const bool shown)
    {
        const bool wanted = shown && has_selection();
        if (wanted == shown_)
        {
            return;
        }
        shown_ = wanted;
        changed();
    }

    void render_debug_model::set_mode(const int mode)
    {
        if (mode < 0 || mode >= mode_count || mode == this->mode())
        {
            return;
        }
        selection_.mode = static_cast<debug_blit_mode>(mode);
        changed();
    }

    void render_debug_model::set_channels(const int channels)
    {
        const auto value = static_cast<std::uint8_t>(channels & rendering::debug_channels_all);
        if (value == selection_.channels || value == 0)
        {
            return;
        }
        selection_.channels = value;
        changed();
    }

    void render_debug_model::set_range_minimum(const double value)
    {
        const auto minimum = static_cast<float>(value);
        if (!std::isfinite(minimum) || minimum == selection_.range_minimum)
        {
            return;
        }
        selection_.range_minimum = minimum;
        changed();
    }

    void render_debug_model::set_range_maximum(const double value)
    {
        const auto maximum = static_cast<float>(value);
        if (!std::isfinite(maximum) || maximum == selection_.range_maximum)
        {
            return;
        }
        selection_.range_maximum = maximum;
        changed();
    }

    void render_debug_model::set_mip(const int mip)
    {
        const int clamped = std::clamp(mip, 0, std::max(0, mip_count() - 1));
        if (clamped == this->mip())
        {
            return;
        }
        selection_.mip = static_cast<std::uint32_t>(clamped);
        changed();
    }

    void render_debug_model::set_slice(const int slice)
    {
        const int clamped = std::clamp(slice, 0, std::max(0, slice_count() - 1));
        if (clamped == this->slice())
        {
            return;
        }
        selection_.slice = static_cast<std::uint32_t>(clamped);
        changed();
    }

    int render_debug_model::mip_count() const
    {
        const rendering::frame_resource_information* const resource = resources_.find(selected_);
        if (resource == nullptr || !resource->is_texture)
        {
            return 1;
        }
        const std::uint32_t mips = resource->texture.mip_levels;
        if (mips != 0)
        {
            return static_cast<int>(mips);
        }
        // The full chain of the resolved size
        std::uint32_t largest = std::max(resource->texture.size.width, resource->texture.size.height);
        int count = 1;
        while (largest > 1)
        {
            largest /= 2;
            ++count;
        }
        return count;
    }

    int render_debug_model::slice_count() const
    {
        const rendering::frame_resource_information* const resource = resources_.find(selected_);
        if (resource == nullptr || !resource->is_texture ||
            resource->texture.dimension == rhi::texture_dimension::texture_3d)
        {
            return 1;
        }
        return static_cast<int>(std::max<std::uint32_t>(1, resource->texture.depth_or_layers));
    }

    void render_debug_model::set_picture_in_picture(const bool enabled)
    {
        if (enabled == picture_in_picture())
        {
            return;
        }
        if (enabled)
        {
            selection_.picture_in_picture =
                rendering::picture_in_picture{ .corner = corner_, .scale = static_cast<float>(scale_) };
        }
        else
        {
            selection_.picture_in_picture.reset();
        }
        changed();
    }

    void render_debug_model::set_corner(const int corner)
    {
        if (corner < 0 || corner > static_cast<int>(rendering::view_corner::bottom_right) ||
            corner == static_cast<int>(corner_))
        {
            return;
        }
        corner_ = static_cast<rendering::view_corner>(corner);
        if (selection_.picture_in_picture)
        {
            selection_.picture_in_picture->corner = corner_;
        }
        changed();
    }

    void render_debug_model::set_scale(const double scale)
    {
        const double clamped = std::clamp(scale, 0.05, 1.0);
        if (!std::isfinite(scale) || clamped == scale_)
        {
            return;
        }
        scale_ = clamped;
        if (selection_.picture_in_picture)
        {
            selection_.picture_in_picture->scale = static_cast<float>(scale_);
        }
        changed();
    }
} // namespace avis::visualizer::ui
