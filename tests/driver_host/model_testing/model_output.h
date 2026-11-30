#ifndef AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_MODEL_OUTPUT_H
#define AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_MODEL_OUTPUT_H

// What a model writes, kept for a test to look at (docs/design/05a-driver-host.md §2.1, §6). Each recorder passes
// everything on to the host's own belief_publisher, so the layers, the ids and the mistakes that make a step a
// host_fault are the host's, and finish_step gives the frames the Workbench would get.

#include "driver_host/belief_publisher.h"
#include "driver_host/model/belief_writer.h"
#include "driver_host/model/debug_draw.h"
#include "driver_host/model/event_sink.h"
#include "driver_host/model/signal_sink.h"
#include "driver_host/scene_stream.h"

#include "avis/error.h"

#include <Eigen/Core>

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host::model_testing
{
    struct recorded_property
    {
        model::property_value value;
        std::string unit;

        bool operator==(const recorded_property&) const = default;
    };

    // An entity as the model left it
    struct recorded_entity
    {
        model::entity_description description; // the pose and the extent are the current ones
        std::map<std::string, recorded_property, std::less<>> properties;
        std::map<std::uint32_t, model::geometry_chunk> chunks;
    };

    enum class drawing_kind : std::uint8_t
    {
        line,
        polyline,
        points,
        box,
        arrow,
        text
    };

    // A primitive in an enabled layer
    struct recorded_drawing
    {
        drawing_kind kind = drawing_kind::line;
        std::string layer;
        std::vector<Eigen::Vector3d> points; // a box's centre, a text's place
        model::pose pose; // a box's
        Eigen::Vector3d extent = Eigen::Vector3d::Zero(); // likewise
        std::string text;
        model::draw_style style;
    };

    class recording_belief_writer final : public model::belief_writer, public model::debug_draw
    {
    public:
        explicit recording_belief_writer(belief_publisher& publisher) noexcept : publisher_{ publisher } {}

        // What's drawn is the last step's only
        void start_step()
        {
            drawings_.clear();
        }

        // ---- What was written
        const std::map<model::entity_id, recorded_entity>& entities() const noexcept
        {
            return entities_;
        }
        // The first of that name, or nullptr
        const recorded_entity* find(std::string_view name) const noexcept;
        const std::map<std::string, recorded_property, std::less<>>& vehicle_properties() const noexcept
        {
            return vehicle_properties_;
        }
        const std::vector<recorded_drawing>& drawings() const noexcept
        {
            return drawings_;
        }
        std::vector<recorded_drawing> drawings(std::string_view layer) const;

        // ---- model::belief_writer
        model::entity_id vehicle() const override;
        model::entity_id create(model::entity_description description) override;
        void remove(model::entity_id entity) override;
        void set_pose(model::entity_id entity, const model::pose& local_pose, bool discontinuity) override;
        void set_extent(model::entity_id entity, const Eigen::Vector3f& extent) override;
        void set_property(
            model::entity_id entity, std::string_view key, model::property_value value, std::string_view unit) override;
        void remove_property(model::entity_id entity, std::string_view key) override;
        void set_geometry(model::entity_id entity, std::uint32_t chunk, model::geometry_chunk geometry) override;
        void remove_geometry(model::entity_id entity, std::uint32_t chunk) override;
        void clear_geometry(model::entity_id entity) override;

        // ---- model::debug_draw
        bool enabled(std::string_view layer) override;
        void line(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const model::draw_style& style) override;
        void polyline(
            std::string_view layer, std::span<const Eigen::Vector3d> points, const model::draw_style& style) override;
        void points(
            std::string_view layer, std::span<const Eigen::Vector3d> points, const model::draw_style& style) override;
        void
            box(std::string_view layer,
                const model::pose& pose,
                const Eigen::Vector3d& extent,
                const model::draw_style& style) override;
        void arrow(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const model::draw_style& style) override;
        void text(
            std::string_view layer,
            const Eigen::Vector3d& position,
            std::string_view text,
            const model::draw_style& style) override;

    private:
        recorded_entity* at(model::entity_id entity);
        std::map<std::string, recorded_property, std::less<>>* properties_of(model::entity_id entity);
        void record(recorded_drawing drawing);

        belief_publisher& publisher_;
        std::map<model::entity_id, recorded_entity> entities_;
        std::map<std::string, recorded_property, std::less<>> vehicle_properties_;
        std::vector<recorded_drawing> drawings_;
    };

    struct recorded_signal
    {
        std::uint64_t step = 0; // whose observe comes next
        std::string name;
        double value = 0.0;
        std::string unit;

        // Bit by bit, so a NaN equals itself
        bool operator==(const recorded_signal& other) const noexcept;
    };

    class signal_recorder final : public model::signal_sink
    {
    public:
        explicit signal_recorder(belief_publisher& publisher) noexcept : publisher_{ publisher } {}

        void start_step(const std::uint64_t step) noexcept
        {
            step_ = step;
        }

        // Every call, in order
        const std::vector<recorded_signal>& signals() const noexcept
        {
            return signals_;
        }
        // A signal's last call, or nullptr
        const recorded_signal* last(std::string_view name) const noexcept;

        void signal(std::string_view name, double value, std::string_view unit) override;

    private:
        belief_publisher& publisher_;
        std::uint64_t step_ = 0;
        std::vector<recorded_signal> signals_;
    };

    struct recorded_event
    {
        std::uint64_t step = 0; // likewise
        std::string name;
        std::string message;

        bool operator==(const recorded_event&) const = default;
    };

    class event_recorder final : public model::event_sink
    {
    public:
        explicit event_recorder(belief_publisher& publisher) noexcept : publisher_{ publisher } {}

        void start_step(const std::uint64_t step) noexcept
        {
            step_ = step;
        }

        const std::vector<recorded_event>& events() const noexcept
        {
            return events_;
        }

        void event(std::string_view name, std::string_view message) override;

    private:
        belief_publisher& publisher_;
        std::uint64_t step_ = 0;
        std::vector<recorded_event> events_;
    };

    // All of a run's. The recorders refer to the publisher, so it stays where it is.
    class model_output
    {
    public:
        explicit model_output(std::span<const std::string> enabled_layers = {});
        model_output(const model_output&) = delete;
        model_output& operator=(const model_output&) = delete;

        // Before a step's advance. What's written at load belongs to step 0.
        void start_step(std::uint64_t step);
        // After its observe. An error is a mistake of the model's.
        result<std::vector<stream_frame>> finish_step(std::uint64_t step);

        belief_publisher publisher;
        recording_belief_writer belief{ publisher };
        signal_recorder signals{ publisher };
        event_recorder events{ publisher };

    private:
        std::uint64_t next_sequence_ = 0;
    };
} // namespace avis::driver_host::model_testing

#endif
