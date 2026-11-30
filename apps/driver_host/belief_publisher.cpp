#include "driver_host/belief_publisher.h"

#include "driver_host/model_conversions.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/vehicle_report.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <span>
#include <utility>
#include <variant>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        using network::keys::host_scene_channel;

        protocol::entity_category to_protocol(const model::entity_category category) noexcept
        {
            switch (category)
            {
            case model::entity_category::group:
                return protocol::entity_category::group;
            case model::entity_category::object:
                return protocol::entity_category::object;
            case model::entity_category::geometry:
                return protocol::entity_category::geometry;
            case model::entity_category::route:
                return protocol::entity_category::route;
            }
            return protocol::entity_category::object;
        }

        protocol::display_shape to_protocol(const model::display_shape shape) noexcept
        {
            switch (shape)
            {
            case model::display_shape::none:
                return protocol::display_shape::none;
            case model::display_shape::box:
                return protocol::display_shape::box;
            case model::display_shape::vehicle:
                return protocol::display_shape::vehicle;
            case model::display_shape::axes:
                return protocol::display_shape::axes;
            }
            return protocol::display_shape::none;
        }

        protocol::geometry_topology to_protocol(const model::geometry_topology topology) noexcept
        {
            switch (topology)
            {
            case model::geometry_topology::triangles:
                return protocol::geometry_topology::triangles;
            case model::geometry_topology::lines:
                return protocol::geometry_topology::lines;
            case model::geometry_topology::line_strip:
                return protocol::geometry_topology::line_strip;
            case model::geometry_topology::points:
                return protocol::geometry_topology::points;
            }
            return protocol::geometry_topology::points;
        }

        constexpr protocol::color to_protocol(const model::color color) noexcept
        {
            return { .r = color.r, .g = color.g, .b = color.b, .a = color.a };
        }

        protocol::geometry_style to_protocol(const model::geometry_style& style) noexcept
        {
            return { .color = to_protocol(style.color),
                     .opacity = style.opacity,
                     .lit = style.lit,
                     .line_width = style.line_width,
                     .point_size = style.point_size,
                     .draw_layer = style.draw_layer == model::draw_layer::overlay ? protocol::draw_layer::overlay :
                                                                                    protocol::draw_layer::world };
        }

        protocol::geometry_chunk to_protocol(const std::uint32_t id, model::geometry_chunk geometry)
        {
            protocol::geometry_chunk chunk{ .chunk = id,
                                            .topology = to_protocol(geometry.topology),
                                            .origin = geometry.origin,
                                            .positions = std::move(geometry.positions),
                                            .style = to_protocol(geometry.style) };
            if (!geometry.indices.empty())
            {
                chunk.indices = std::move(geometry.indices);
            }
            if (!geometry.normals.empty())
            {
                chunk.normals = std::move(geometry.normals);
            }
            if (!geometry.colors.empty())
            {
                std::vector<protocol::color>& colors = chunk.colors.emplace();
                colors.reserve(geometry.colors.size());
                for (const model::color color : geometry.colors)
                {
                    colors.push_back(to_protocol(color));
                }
            }
            if (!geometry.labels.empty())
            {
                std::vector<protocol::geometry_label>& labels = chunk.labels.emplace();
                labels.reserve(geometry.labels.size());
                for (model::geometry_label& label : geometry.labels)
                {
                    labels.push_back({ .position = label.position, .text = std::move(label.text) });
                }
            }
            return chunk;
        }

        bool all_finite(const std::vector<Eigen::Vector3f>& vectors) noexcept
        {
            return std::ranges::all_of(vectors, [](const Eigen::Vector3f& v) { return v.allFinite(); });
        }

        // A drawing's numbers: they're sent in single precision
        bool finite(const Eigen::Vector3d& vector) noexcept
        {
            return vector.cast<float>().allFinite();
        }

        bool finite(const model::draw_style& style) noexcept
        {
            return std::isfinite(style.size);
        }

        bool finite(const std::span<const Eigen::Vector3d> points) noexcept
        {
            return std::ranges::all_of(points, [](const Eigen::Vector3d& p) { return finite(p); });
        }

        // What's wrong with it, or nullptr
        const char* check_pose(const protocol::pose& pose) noexcept
        {
            if (!pose.position.allFinite() || !pose.orientation.coeffs().allFinite())
            {
                return "isn't finite";
            }
            const double norm = pose.orientation.cast<double>().norm();
            if (std::abs(norm - 1.0) > protocol::world_host::unit_quaternion_tolerance)
            {
                return "has no unit quaternion";
            }
            return nullptr;
        }

        // Likewise; the rules of the Workbench's meshes
        std::optional<std::string> check_geometry(const model::geometry_chunk& chunk)
        {
            const std::size_t count = chunk.positions.size();
            if (!chunk.origin.allFinite() || !all_finite(chunk.positions) || !all_finite(chunk.normals) ||
                !std::ranges::all_of(chunk.labels, [](const auto& label) { return label.position.allFinite(); }) ||
                !std::isfinite(chunk.style.opacity) || !std::isfinite(chunk.style.line_width) ||
                !std::isfinite(chunk.style.point_size))
            {
                return "has numbers that aren't finite";
            }
            if (!chunk.normals.empty() && chunk.normals.size() != count)
            {
                return std::format("has {} normals for {} positions", chunk.normals.size(), count);
            }
            if (!chunk.colors.empty() && chunk.colors.size() != count)
            {
                return std::format("has {} colours for {} positions", chunk.colors.size(), count);
            }
            if (chunk.topology == model::geometry_topology::points && !chunk.indices.empty())
            {
                return "has indices, which points can't have";
            }
            for (const std::uint32_t index : chunk.indices)
            {
                if (index >= count)
                {
                    return std::format("has the index {}, but only {} positions", index, count);
                }
            }
            const std::size_t corners = chunk.indices.empty() ? count : chunk.indices.size();
            if (chunk.topology == model::geometry_topology::triangles && corners % 3 != 0)
            {
                return std::format("has {} corners, which make no whole triangles", corners);
            }
            if (chunk.topology == model::geometry_topology::lines && corners % 2 != 0)
            {
                return std::format("has {} ends, which make no whole lines", corners);
            }
            return std::nullopt;
        }

        bool is_numeric(const protocol::property_value& value) noexcept
        {
            return value.type() == protocol::property_type::integer || value.type() == protocol::property_type::number;
        }

        bool is_finite(const model::property_value& value) noexcept
        {
            if (const auto* number = std::get_if<double>(&value))
            {
                return std::isfinite(*number);
            }
            if (const auto* vector = std::get_if<Eigen::Vector3d>(&value))
            {
                return vector->allFinite();
            }
            return true;
        }

        std::size_t bytes_of(const protocol::geometry_chunk& chunk) noexcept
        {
            std::size_t bytes = chunk.positions.size() * sizeof(Eigen::Vector3f);
            bytes += chunk.indices ? chunk.indices->size() * sizeof(std::uint32_t) : 0;
            bytes += chunk.normals ? chunk.normals->size() * sizeof(Eigen::Vector3f) : 0;
            bytes += chunk.colors ? chunk.colors->size() * sizeof(protocol::color) : 0;
            if (chunk.labels)
            {
                for (const protocol::geometry_label& label : *chunk.labels)
                {
                    bytes += sizeof(Eigen::Vector3f) + sizeof(std::uint32_t) + label.text.size();
                }
            }
            return bytes;
        }
    } // namespace

    // ---- The stores

    void belief_publisher::property_store::set(
        const std::string_view key, model::property_value value, const std::string_view unit)
    {
        protocol::property_value wanted{ .value = std::move(value) };
        const auto [found, added] = records_.try_emplace(std::string{ key });
        record& property = found->second;
        if (!added && !is_numeric(wanted) && property.value.value == wanted.value && property.unit == unit)
        {
            return;
        }
        property.value = std::move(wanted);
        property.unit = unit;
        property.changed = true;
        property.published |= removed_.erase(found->first) != 0;
    }

    void belief_publisher::property_store::remove(const std::string_view key)
    {
        const auto found = records_.find(key);
        if (found == records_.end())
        {
            return;
        }
        if (found->second.published)
        {
            removed_.insert(found->first);
        }
        records_.erase(found);
    }

    void belief_publisher::property_store::forget_published()
    {
        removed_.clear();
        for (auto& [key, property] : records_)
        {
            property.changed = true;
            property.published = false;
        }
    }

    std::optional<protocol::property_update> belief_publisher::property_store::take_update(const wire_id entity)
    {
        protocol::property_update update{ .entity = entity, .set = {}, .removed = {} };
        for (auto& [key, property] : records_)
        {
            if (property.changed)
            {
                update.set.push_back({ .key = key, .value = property.value, .unit = property.unit });
                property.changed = false;
                property.published = true;
            }
        }
        update.removed.assign(removed_.begin(), removed_.end());
        removed_.clear();
        if (update.set.empty() && update.removed.empty())
        {
            return std::nullopt;
        }
        return update;
    }

    void belief_publisher::chunk_store::set(protocol::geometry_chunk chunk)
    {
        const std::uint32_t id = chunk.chunk;
        record& stored = records_[id];
        stored.chunk = std::move(chunk);
        stored.changed = true;
        stored.published |= removed_.erase(id) != 0;
    }

    void belief_publisher::chunk_store::remove(const std::uint32_t chunk)
    {
        const auto found = records_.find(chunk);
        if (found == records_.end())
        {
            return;
        }
        if (found->second.published)
        {
            removed_.insert(chunk);
        }
        records_.erase(found);
    }

    void belief_publisher::chunk_store::clear()
    {
        clear_ = clear_ || !removed_.empty() ||
                 std::ranges::any_of(records_, [](const auto& entry) { return entry.second.published; });
        records_.clear();
        removed_.clear();
    }

    void belief_publisher::chunk_store::forget_published()
    {
        removed_.clear();
        clear_ = false;
        for (auto& [id, stored] : records_)
        {
            stored.changed = true;
            stored.published = false;
        }
    }

    belief_publisher::chunk_store::changes belief_publisher::chunk_store::take_changes(const bool keep)
    {
        changes taken{ .chunks = {}, .clear = std::exchange(clear_, false) };
        for (auto& [id, stored] : records_)
        {
            if (!stored.changed)
            {
                continue;
            }
            stored.changed = false;
            stored.published = true;
            if (keep)
            {
                taken.chunks.push_back(stored.chunk);
            }
            else
            {
                taken.chunks.push_back(std::exchange(stored.chunk, {}));
            }
        }
        for (const std::uint32_t id : removed_)
        {
            taken.chunks.push_back({ .chunk = id, .operation = protocol::chunk_operation::remove });
        }
        removed_.clear();
        std::ranges::sort(taken.chunks, {}, &protocol::geometry_chunk::chunk);
        return taken;
    }

    // ---- The run

    belief_publisher::belief_publisher(const std::size_t geometry_bytes) : geometry_bytes_{ geometry_bytes } {}

    void belief_publisher::start_run(
        const std::string_view host_id, const std::uint8_t host_index, const protocol::entity_id vehicle)
    {
        host_id_ = host_id;
        host_index_ = host_index;
        vehicle_ = vehicle;
        last_model_id_ = 0;
        last_wire_id_ = 0;
        mistake_.reset();
        entities_.clear();
        vehicle_properties_ = {};
        drawings_.clear();
        events_.clear();
        removed_.clear();
        published_.clear();
        enabled_.clear();
        used_layers_.clear();
        const std::scoped_lock lock{ mutex_ };
        known_layers_.clear();
    }

    void belief_publisher::enable_layers(const std::span<const std::string> layers)
    {
        enabled_ = { layers.begin(), layers.end() };
    }

    std::vector<std::string> belief_publisher::known_layers() const
    {
        const std::scoped_lock lock{ mutex_ };
        return { known_layers_.begin(), known_layers_.end() };
    }

    void belief_publisher::use_layer(const std::string_view layer)
    {
        if (layer.empty() || used_layers_.contains(layer))
        {
            return;
        }
        used_layers_.emplace(layer);
        const std::scoped_lock lock{ mutex_ };
        known_layers_.emplace(layer);
    }

    bool belief_publisher::is_enabled(const std::string_view layer) const
    {
        return !layer.empty() && enabled_.contains(layer);
    }

    void belief_publisher::mistake(std::string what)
    {
        if (!mistake_)
        {
            mistake_ = std::move(what);
        }
    }

    std::string belief_publisher::name_of(const model::entity_id entity) const
    {
        if (entity == vehicle_)
        {
            return "the vehicle";
        }
        const auto found = entities_.find(entity);
        return found != entities_.end() ? std::format("'{}'", found->second.description.name) :
                                          std::format("{:#x}", entity);
    }

    protocol::entity_id belief_publisher::next_wire_id() noexcept
    {
        return protocol::make_entity_id(protocol::entity_source::host, host_index_, ++last_wire_id_);
    }

    belief_publisher::entity_record* belief_publisher::find(const model::entity_id entity, const std::string_view call)
    {
        const auto found = entities_.find(entity);
        if (found != entities_.end())
        {
            return &found->second;
        }
        mistake(
            entity == vehicle_ ? std::format("{} on the vehicle entity, which is the World's", call) :
                                 std::format("{} on the entity {:#x}, which doesn't exist", call, entity));
        return nullptr;
    }

    belief_publisher::property_store*
        belief_publisher::properties_of(const model::entity_id entity, const std::string_view call)
    {
        if (entity == vehicle_)
        {
            return &vehicle_properties_;
        }
        entity_record* record = find(entity, call);
        return record != nullptr ? &record->properties : nullptr;
    }

    belief_publisher::entity_record*
        belief_publisher::geometry_of(const model::entity_id entity, const std::string_view call)
    {
        entity_record* record = find(entity, call);
        if (record != nullptr && record->description.category != protocol::entity_category::geometry &&
            record->description.category != protocol::entity_category::route)
        {
            mistake(std::format("{} on {}, which is neither geometry nor a route", call, name_of(entity)));
            return nullptr;
        }
        return record;
    }

    // ---- Belief

    model::entity_id belief_publisher::vehicle() const
    {
        return vehicle_;
    }

    model::entity_id belief_publisher::create(model::entity_description description)
    {
        const model::entity_id id =
            protocol::make_entity_id(protocol::entity_source::host, host_index_, ++last_model_id_);
        use_layer(description.layer);

        entity_record* parent = nullptr;
        if (description.parent != model::no_entity && description.parent != vehicle_)
        {
            const auto found = entities_.find(description.parent);
            if (found == entities_.end())
            {
                mistake(
                    std::format(
                        "create of '{}' under the entity {:#x}, which doesn't exist",
                        description.name,
                        description.parent));
                return id;
            }
            parent = &found->second;
        }
        const protocol::pose local_pose = driver_host::to_protocol(description.local_pose);
        if (const char* wrong = check_pose(local_pose))
        {
            mistake(std::format("the pose of '{}' {}", description.name, wrong));
        }
        if (!description.display.extent.allFinite() || !std::isfinite(description.display.opacity))
        {
            mistake(std::format("the display of '{}' isn't finite", description.name));
        }

        entity_record record;
        record.parent = description.parent;
        record.layered = !description.layer.empty() || (parent != nullptr && parent->layered);
        auto flags = protocol::entity_flags::none;
        if (description.pickable)
        {
            flags = flags | protocol::entity_flags::pickable;
        }
        if (description.hidden_by_default)
        {
            flags = flags | protocol::entity_flags::hidden_by_default;
        }
        record.description = { .kind = protocol::entity_operation_kind::create,
                               .name = std::move(description.name),
                               .category = to_protocol(description.category),
                               .flags = flags,
                               .layer = std::move(description.layer),
                               .display = { .shape = to_protocol(description.display.shape),
                                            .extent = description.display.extent,
                                            .color = to_protocol(description.display.color),
                                            .opacity = description.display.opacity },
                               .local_pose = local_pose };
        entities_.emplace(id, std::move(record));
        if (parent != nullptr)
        {
            parent->children.insert(id);
        }
        return id;
    }

    void belief_publisher::remove(const model::entity_id entity)
    {
        if (entity_record* record = find(entity, "remove"))
        {
            if (const auto parent = entities_.find(record->parent); parent != entities_.end())
            {
                parent->second.children.erase(entity);
            }
            erase(entity);
        }
    }

    void belief_publisher::erase(const model::entity_id entity)
    {
        std::vector<model::entity_id> remaining{ entity };
        while (!remaining.empty())
        {
            const auto found = entities_.find(remaining.back());
            remaining.pop_back();
            remaining.insert(remaining.end(), found->second.children.begin(), found->second.children.end());
            unpublish(found->second);
            entities_.erase(found);
        }
    }

    void belief_publisher::unpublish(entity_record& record)
    {
        if (record.wire == protocol::no_entity)
        {
            return;
        }
        removed_.emplace(record.wire, record.wire_parent);
        record.wire = protocol::no_entity;
        record.wire_parent = protocol::no_entity;
        record.properties.forget_published();
        record.chunks.forget_published();
    }

    void belief_publisher::set_pose(
        const model::entity_id entity, const model::pose& local_pose, const bool discontinuity)
    {
        entity_record* record = find(entity, "set_pose");
        if (record == nullptr)
        {
            return;
        }
        const protocol::pose wanted = driver_host::to_protocol(local_pose);
        if (const char* wrong = check_pose(wanted))
        {
            mistake(std::format("the pose of {} {}", name_of(entity), wrong));
            return;
        }
        protocol::pose& current = record->description.local_pose;
        const bool moved =
            wanted.position != current.position || wanted.orientation.coeffs() != current.orientation.coeffs();
        current = wanted;
        record->pose_changed = record->pose_changed || moved || discontinuity;
        record->discontinuous = record->discontinuous || discontinuity;
    }

    void belief_publisher::set_extent(const model::entity_id entity, const Eigen::Vector3f& extent)
    {
        entity_record* record = find(entity, "set_extent");
        if (record == nullptr)
        {
            return;
        }
        if (!extent.allFinite())
        {
            mistake(std::format("the extent of {} isn't finite", name_of(entity)));
            return;
        }
        record->extent_changed = record->extent_changed || extent != record->description.display.extent;
        record->description.display.extent = extent;
    }

    void belief_publisher::set_property(
        const model::entity_id entity,
        const std::string_view key,
        model::property_value value,
        const std::string_view unit)
    {
        property_store* properties = properties_of(entity, "set_property");
        if (properties == nullptr)
        {
            return;
        }
        if (key.empty())
        {
            mistake(std::format("a property of {} has no key", name_of(entity)));
            return;
        }
        if (!is_finite(value))
        {
            mistake(std::format("the property '{}' of {} isn't finite", key, name_of(entity)));
            return;
        }
        properties->set(key, std::move(value), unit);
    }

    void belief_publisher::remove_property(const model::entity_id entity, const std::string_view key)
    {
        if (property_store* properties = properties_of(entity, "remove_property"))
        {
            properties->remove(key);
        }
    }

    void belief_publisher::set_geometry(
        const model::entity_id entity, const std::uint32_t chunk, model::geometry_chunk geometry)
    {
        entity_record* record = geometry_of(entity, "set_geometry");
        if (record == nullptr)
        {
            return;
        }
        if (const auto wrong = check_geometry(geometry))
        {
            mistake(std::format("the geometry chunk {} of {} {}", chunk, name_of(entity), *wrong));
            return;
        }
        record->chunks.set(to_protocol(chunk, std::move(geometry)));
    }

    void belief_publisher::remove_geometry(const model::entity_id entity, const std::uint32_t chunk)
    {
        if (entity_record* record = geometry_of(entity, "remove_geometry"))
        {
            record->chunks.remove(chunk);
        }
    }

    void belief_publisher::clear_geometry(const model::entity_id entity)
    {
        if (entity_record* record = geometry_of(entity, "clear_geometry"))
        {
            record->chunks.clear();
        }
    }

    // ---- Drawing

    bool belief_publisher::enabled(const std::string_view layer)
    {
        use_layer(layer);
        return is_enabled(layer);
    }

    layer_drawing* belief_publisher::drawing_of(const std::string_view layer)
    {
        use_layer(layer);
        if (!is_enabled(layer))
        {
            return nullptr;
        }
        auto found = drawings_.find(layer);
        if (found == drawings_.end())
        {
            found = drawings_.try_emplace(std::string{ layer }).first;
        }
        return &found->second.drawing;
    }

    bool belief_publisher::check_drawn(const bool finite, const std::string_view layer)
    {
        if (!finite)
        {
            mistake(std::format("a drawing in the layer '{}' isn't finite", layer));
        }
        return finite;
    }

    void belief_publisher::line(
        const std::string_view layer,
        const Eigen::Vector3d& from,
        const Eigen::Vector3d& to,
        const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing != nullptr && check_drawn(finite(from) && finite(to) && finite(style), layer))
        {
            drawing->line(from, to, style);
        }
    }

    void belief_publisher::polyline(
        const std::string_view layer, const std::span<const Eigen::Vector3d> points, const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing == nullptr || !check_drawn(finite(points) && finite(style), layer))
        {
            return;
        }
        for (std::size_t end = 1; end < points.size(); ++end)
        {
            drawing->line(points[end - 1], points[end], style);
        }
    }

    void belief_publisher::points(
        const std::string_view layer, const std::span<const Eigen::Vector3d> points, const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing == nullptr || !check_drawn(finite(points) && finite(style), layer))
        {
            return;
        }
        for (const Eigen::Vector3d& point : points)
        {
            drawing->point(point, style);
        }
    }

    void belief_publisher::box(
        const std::string_view layer,
        const model::pose& pose,
        const Eigen::Vector3d& extent,
        const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing != nullptr &&
            check_drawn(
                finite(pose.position) && pose.orientation.coeffs().allFinite() && finite(extent) && finite(style),
                layer))
        {
            drawing->box(pose, extent, style);
        }
    }

    void belief_publisher::arrow(
        const std::string_view layer,
        const Eigen::Vector3d& from,
        const Eigen::Vector3d& to,
        const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing != nullptr && check_drawn(finite(from) && finite(to) && finite(style), layer))
        {
            drawing->arrow(from, to, style);
        }
    }

    void belief_publisher::text(
        const std::string_view layer,
        const Eigen::Vector3d& position,
        const std::string_view text,
        const model::draw_style& style)
    {
        layer_drawing* drawing = drawing_of(layer);
        if (drawing != nullptr && check_drawn(finite(position), layer))
        {
            drawing->text(position, text, style.color);
        }
    }

    // ---- Signals and events

    void belief_publisher::signal(const std::string_view name, const double value, const std::string_view unit)
    {
        if (name.empty())
        {
            mistake("a signal has no name");
        }
        else if (!std::isfinite(value))
        {
            mistake(std::format("the signal '{}' isn't finite", name));
        }
        else
        {
            vehicle_properties_.set(name, value, unit);
        }
    }

    void belief_publisher::event(const std::string_view name, const std::string_view message)
    {
        events_.push_back(
            { .kind = protocol::timeline_event_kind::model_event,
              .host_id = host_id_,
              .name = std::string{ name },
              .message = std::string{ message } });
    }

    // ---- The step

    protocol::entity_update belief_publisher::take_operations(const std::uint64_t step)
    {
        std::vector<protocol::entity_operation> created;
        const auto publish = [&](entity_record& record, const wire_id wire_parent)
        {
            record.wire = next_wire_id();
            record.wire_parent = wire_parent;
            record.pose_changed = false; // the operation has them
            record.extent_changed = false;
            record.discontinuous = false;
            protocol::entity_operation operation = record.description;
            operation.entity = record.wire;
            operation.parent = wire_parent;
            created.push_back(std::move(operation));
        };

        published_.clear();
        for (auto& [id, record] : entities_)
        {
            wire_id wire_parent = protocol::no_entity;
            bool visible = record.description.layer.empty() || is_enabled(record.description.layer);
            if (record.parent == vehicle_)
            {
                wire_parent = vehicle_;
            }
            else if (record.parent != model::no_entity)
            {
                wire_parent = entities_.at(record.parent).wire;
                visible = visible && wire_parent != protocol::no_entity;
            }
            if (!visible)
            {
                unpublish(record);
                continue;
            }
            if (record.wire == protocol::no_entity)
            {
                publish(record, wire_parent);
            }
            published_.emplace(record.wire, &record);
        }
        for (auto& [layer, record] : drawings_)
        {
            if (!is_enabled(layer))
            {
                record.drawing = {};
                if (record.wire != protocol::no_entity)
                {
                    removed_.emplace(record.wire, protocol::no_entity);
                    record.wire = protocol::no_entity;
                    record.published = false;
                }
            }
            else if (record.wire == protocol::no_entity && !record.drawing.empty())
            {
                record.wire = next_wire_id();
                created.push_back(
                    { .kind = protocol::entity_operation_kind::create,
                      .entity = record.wire,
                      .name = layer,
                      .category = protocol::entity_category::geometry,
                      .layer = layer });
            }
        }

        // Sorted by id: what's removed is older than what's created. A removal takes the subtree with it.
        protocol::entity_update update{ .step_index = step, .operations = {} };
        for (const auto& [entity, parent] : removed_)
        {
            if (!removed_.contains(parent))
            {
                update.operations.push_back({ .kind = protocol::entity_operation_kind::remove, .entity = entity });
            }
        }
        removed_.clear();
        std::ranges::move(created, std::back_inserter(update.operations));
        return update;
    }

    protocol::transform_update belief_publisher::take_transforms(const std::uint64_t step)
    {
        protocol::transform_update update{ .step_index = step, .transforms = {}, .discontinuous = {} };
        for (const auto& [wire, record] : published_)
        {
            if (!record->pose_changed && !record->extent_changed)
            {
                continue;
            }
            protocol::transform_entry entry{ .entity = wire, .local_pose = record->description.local_pose };
            if (record->extent_changed)
            {
                entry.extent = record->description.display.extent;
            }
            update.transforms.push_back(std::move(entry));
            if (record->discontinuous)
            {
                update.discontinuous.push_back(wire);
            }
            record->pose_changed = false;
            record->extent_changed = false;
            record->discontinuous = false;
        }
        return update;
    }

    protocol::entity_properties belief_publisher::take_properties(const std::uint64_t step)
    {
        protocol::entity_properties properties{ .step_index = step, .updates = {} };
        if (auto update = vehicle_properties_.take_update(vehicle_)) // the World's ids are below the hosts'
        {
            properties.updates.push_back(std::move(*update));
        }
        for (const auto& [wire, record] : published_)
        {
            if (auto update = record->properties.take_update(wire))
            {
                properties.updates.push_back(std::move(*update));
            }
        }
        return properties;
    }

    std::vector<protocol::geometry_update> belief_publisher::take_geometry(const std::uint64_t step)
    {
        std::map<wire_id, chunk_store::changes> by_entity;
        for (const auto& [wire, record] : published_)
        {
            if (auto changes = record->chunks.take_changes(record->layered); changes.clear || !changes.chunks.empty())
            {
                by_entity.emplace(wire, std::move(changes));
            }
        }
        for (auto& [layer, record] : drawings_)
        {
            const bool drawn = !record.drawing.empty();
            if (record.wire != protocol::no_entity && (drawn || record.published))
            {
                by_entity.emplace(
                    record.wire,
                    chunk_store::changes{ .chunks = record.drawing.take_chunks(geometry_bytes_), .clear = true });
                record.published = drawn;
            }
        }

        std::vector<protocol::geometry_update> updates;
        for (auto& [wire, changes] : by_entity)
        {
            protocol::geometry_update update{
                .step_index = step, .entity = wire, .chunks = {}, .clear = changes.clear
            };
            std::size_t bytes = 0;
            for (protocol::geometry_chunk& chunk : changes.chunks)
            {
                const std::size_t size = bytes_of(chunk);
                if (!update.chunks.empty() && bytes + size > geometry_bytes_)
                {
                    updates.push_back(std::move(update));
                    update = { .step_index = step, .entity = wire, .chunks = {}, .clear = false };
                    bytes = 0;
                }
                update.chunks.push_back(std::move(chunk));
                bytes += size;
            }
            updates.push_back(std::move(update));
        }
        return updates;
    }

    result<std::vector<stream_frame>>
        belief_publisher::finish_step(const std::uint64_t step, const std::uint64_t first_sequence)
    {
        if (mistake_)
        {
            return std::unexpected{ make_error(generic_error_kind::logic_error, *mistake_) };
        }

        std::vector<stream_frame> frames;
        result<void> outcome; // the first failure: a message over its limit
        const auto add = [&](const host_scene_channel channel, const std::string_view what, const auto& message)
        {
            if (!outcome)
            {
                return;
            }
            auto encoded = network::encode_message(first_sequence + frames.size(), message);
            if (!encoded)
            {
                outcome = std::unexpected{ make_error(
                    generic_error_kind::logic_error,
                    std::format("the step's {} can't be published: {}", what, encoded.error().message)) };
                return;
            }
            frames.push_back({ .channel = channel, .frame = std::move(*encoded) });
        };

        // 02 §6's order
        if (const auto operations = take_operations(step); !operations.operations.empty())
        {
            add(host_scene_channel::entity, "entities", operations);
        }
        if (const auto transforms = take_transforms(step); !transforms.transforms.empty())
        {
            add(host_scene_channel::transform, "poses", transforms);
        }
        if (const auto properties = take_properties(step); !properties.updates.empty())
        {
            add(host_scene_channel::properties, "properties", properties);
        }
        for (const protocol::geometry_update& update : take_geometry(step))
        {
            add(host_scene_channel::geometry, "geometry", update);
        }
        if (const protocol::timeline_event events{ .step_index = step, .events = std::exchange(events_, {}) };
            !events.events.empty())
        {
            add(host_scene_channel::event, "events", events);
        }
        published_.clear();
        if (!outcome)
        {
            return std::unexpected{ std::move(outcome).error() };
        }
        return frames;
    }
} // namespace avis::driver_host
