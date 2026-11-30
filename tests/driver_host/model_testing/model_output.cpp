#include "driver_host/model_testing/model_output.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <utility>

namespace avis::driver_host::model_testing
{
    namespace
    {
        namespace protocol = network::protocol;
    } // namespace

    // ---- Belief

    const recorded_entity* recording_belief_writer::find(const std::string_view name) const noexcept
    {
        const auto found =
            std::ranges::find_if(entities_, [&](const auto& entry) { return entry.second.description.name == name; });
        return found != entities_.end() ? &found->second : nullptr;
    }

    std::vector<recorded_drawing> recording_belief_writer::drawings(const std::string_view layer) const
    {
        std::vector<recorded_drawing> found;
        std::ranges::copy_if(
            drawings_,
            std::back_inserter(found),
            [&](const recorded_drawing& drawing) { return drawing.layer == layer; });
        return found;
    }

    recorded_entity* recording_belief_writer::at(const model::entity_id entity)
    {
        const auto found = entities_.find(entity);
        return found != entities_.end() ? &found->second : nullptr;
    }

    std::map<std::string, recorded_property, std::less<>>*
        recording_belief_writer::properties_of(const model::entity_id entity)
    {
        if (entity == vehicle())
        {
            return &vehicle_properties_;
        }
        recorded_entity* const found = at(entity);
        return found != nullptr ? &found->properties : nullptr;
    }

    model::entity_id recording_belief_writer::vehicle() const
    {
        return publisher_.vehicle();
    }

    model::entity_id recording_belief_writer::create(model::entity_description description)
    {
        const model::entity_id entity = publisher_.create(description);
        entities_[entity].description = std::move(description);
        return entity;
    }

    void recording_belief_writer::remove(const model::entity_id entity)
    {
        publisher_.remove(entity);
        if (entities_.erase(entity) == 0)
        {
            return;
        }
        // A parent's id is below its children's
        std::set<model::entity_id> removed{ entity };
        for (auto other = entities_.upper_bound(entity); other != entities_.end();)
        {
            if (removed.contains(other->second.description.parent))
            {
                removed.insert(other->first);
                other = entities_.erase(other);
            }
            else
            {
                ++other;
            }
        }
    }

    void recording_belief_writer::set_pose(
        const model::entity_id entity, const model::pose& local_pose, const bool discontinuity)
    {
        publisher_.set_pose(entity, local_pose, discontinuity);
        if (recorded_entity* const found = at(entity))
        {
            found->description.local_pose = local_pose;
        }
    }

    void recording_belief_writer::set_extent(const model::entity_id entity, const Eigen::Vector3f& extent)
    {
        publisher_.set_extent(entity, extent);
        if (recorded_entity* const found = at(entity))
        {
            found->description.display.extent = extent;
        }
    }

    void recording_belief_writer::set_property(
        const model::entity_id entity,
        const std::string_view key,
        model::property_value value,
        const std::string_view unit)
    {
        publisher_.set_property(entity, key, value, unit);
        if (auto* const properties = properties_of(entity))
        {
            properties->insert_or_assign(
                std::string{ key }, recorded_property{ .value = std::move(value), .unit = std::string{ unit } });
        }
    }

    void recording_belief_writer::remove_property(const model::entity_id entity, const std::string_view key)
    {
        publisher_.remove_property(entity, key);
        if (auto* const properties = properties_of(entity))
        {
            properties->erase(std::string{ key });
        }
    }

    void recording_belief_writer::set_geometry(
        const model::entity_id entity, const std::uint32_t chunk, model::geometry_chunk geometry)
    {
        publisher_.set_geometry(entity, chunk, geometry);
        if (recorded_entity* const found = at(entity))
        {
            found->chunks.insert_or_assign(chunk, std::move(geometry));
        }
    }

    void recording_belief_writer::remove_geometry(const model::entity_id entity, const std::uint32_t chunk)
    {
        publisher_.remove_geometry(entity, chunk);
        if (recorded_entity* const found = at(entity))
        {
            found->chunks.erase(chunk);
        }
    }

    void recording_belief_writer::clear_geometry(const model::entity_id entity)
    {
        publisher_.clear_geometry(entity);
        if (recorded_entity* const found = at(entity))
        {
            found->chunks.clear();
        }
    }

    // ---- Drawing

    void recording_belief_writer::record(recorded_drawing drawing)
    {
        if (publisher_.enabled(drawing.layer))
        {
            drawings_.push_back(std::move(drawing));
        }
    }

    bool recording_belief_writer::enabled(const std::string_view layer)
    {
        return publisher_.enabled(layer);
    }

    void recording_belief_writer::line(
        const std::string_view layer,
        const Eigen::Vector3d& from,
        const Eigen::Vector3d& to,
        const model::draw_style& style)
    {
        publisher_.line(layer, from, to, style);
        record({ .kind = drawing_kind::line, .layer = std::string{ layer }, .points = { from, to }, .style = style });
    }

    void recording_belief_writer::polyline(
        const std::string_view layer, const std::span<const Eigen::Vector3d> points, const model::draw_style& style)
    {
        publisher_.polyline(layer, points, style);
        record(
            { .kind = drawing_kind::polyline,
              .layer = std::string{ layer },
              .points = { points.begin(), points.end() },
              .style = style });
    }

    void recording_belief_writer::points(
        const std::string_view layer, const std::span<const Eigen::Vector3d> points, const model::draw_style& style)
    {
        publisher_.points(layer, points, style);
        record(
            { .kind = drawing_kind::points,
              .layer = std::string{ layer },
              .points = { points.begin(), points.end() },
              .style = style });
    }

    void recording_belief_writer::box(
        const std::string_view layer,
        const model::pose& pose,
        const Eigen::Vector3d& extent,
        const model::draw_style& style)
    {
        publisher_.box(layer, pose, extent, style);
        record(
            { .kind = drawing_kind::box,
              .layer = std::string{ layer },
              .points = { pose.position },
              .pose = pose,
              .extent = extent,
              .style = style });
    }

    void recording_belief_writer::arrow(
        const std::string_view layer,
        const Eigen::Vector3d& from,
        const Eigen::Vector3d& to,
        const model::draw_style& style)
    {
        publisher_.arrow(layer, from, to, style);
        record({ .kind = drawing_kind::arrow, .layer = std::string{ layer }, .points = { from, to }, .style = style });
    }

    void recording_belief_writer::text(
        const std::string_view layer,
        const Eigen::Vector3d& position,
        const std::string_view text,
        const model::draw_style& style)
    {
        publisher_.text(layer, position, text, style);
        record(
            { .kind = drawing_kind::text,
              .layer = std::string{ layer },
              .points = { position },
              .text = std::string{ text },
              .style = style });
    }

    // ---- Signals and events

    bool recorded_signal::operator==(const recorded_signal& other) const noexcept
    {
        return step == other.step && name == other.name &&
               std::bit_cast<std::uint64_t>(value) == std::bit_cast<std::uint64_t>(other.value) && unit == other.unit;
    }

    const recorded_signal* signal_recorder::last(const std::string_view name) const noexcept
    {
        const auto found = std::find_if(
            signals_.rbegin(), signals_.rend(), [&](const recorded_signal& signal) { return signal.name == name; });
        return found != signals_.rend() ? &*found : nullptr;
    }

    void signal_recorder::signal(const std::string_view name, const double value, const std::string_view unit)
    {
        publisher_.signal(name, value, unit);
        signals_.push_back({ .step = step_, .name = std::string{ name }, .value = value, .unit = std::string{ unit } });
    }

    void event_recorder::event(const std::string_view name, const std::string_view message)
    {
        publisher_.event(name, message);
        events_.push_back({ .step = step_, .name = std::string{ name }, .message = std::string{ message } });
    }

    // ---- All of them

    model_output::model_output(const std::span<const std::string> enabled_layers)
    {
        publisher.start_run("host-a", 0, protocol::make_entity_id(protocol::entity_source::world, 0, 1));
        publisher.enable_layers(enabled_layers);
    }

    void model_output::start_step(const std::uint64_t step)
    {
        if (step > 0)
        {
            belief.start_step();
        }
        signals.start_step(step);
        events.start_step(step);
    }

    result<std::vector<stream_frame>> model_output::finish_step(const std::uint64_t step)
    {
        auto frames = publisher.finish_step(step, next_sequence_);
        if (frames)
        {
            next_sequence_ += frames->size();
        }
        return frames;
    }
} // namespace avis::driver_host::model_testing
