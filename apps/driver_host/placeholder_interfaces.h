#ifndef AVIS_DRIVER_HOST_PLACEHOLDER_INTERFACES_H
#define AVIS_DRIVER_HOST_PLACEHOLDER_INTERFACES_H

// What a model reaches the Workbench through until belief_publisher (task 20.7) exists: what's written or drawn goes
// nowhere.

#include "driver_host/model/belief_writer.h"
#include "driver_host/model/debug_draw.h"
#include "driver_host/model/event_sink.h"
#include "driver_host/model/signal_sink.h"
#include "driver_host/step_output.h"

namespace avis::driver_host
{
    class placeholder_output final :
        public model::belief_writer,
        public model::debug_draw,
        public model::signal_sink,
        public model::event_sink,
        public step_output
    {
    public:
        model::entity_id vehicle() const override
        {
            return 1;
        }

        model::entity_id create(model::entity_description) override
        {
            return ++last_;
        }

        void remove(model::entity_id) override {}
        void set_pose(model::entity_id, const model::pose&, bool) override {}
        void set_extent(model::entity_id, const Eigen::Vector3f&) override {}
        void set_property(model::entity_id, std::string_view, model::property_value, std::string_view) override {}
        void remove_property(model::entity_id, std::string_view) override {}
        void set_geometry(model::entity_id, std::uint32_t, model::geometry_chunk) override {}
        void remove_geometry(model::entity_id, std::uint32_t) override {}
        void clear_geometry(model::entity_id) override {}

        bool enabled(std::string_view) override
        {
            return false;
        }

        void line(std::string_view, const Eigen::Vector3d&, const Eigen::Vector3d&, const model::draw_style&) override
        {}
        void polyline(std::string_view, std::span<const Eigen::Vector3d>, const model::draw_style&) override {}
        void points(std::string_view, std::span<const Eigen::Vector3d>, const model::draw_style&) override {}
        void box(std::string_view, const model::pose&, const Eigen::Vector3d&, const model::draw_style&) override {}
        void arrow(std::string_view, const Eigen::Vector3d&, const Eigen::Vector3d&, const model::draw_style&) override
        {}
        void text(std::string_view, const Eigen::Vector3d&, std::string_view, const model::draw_style&) override {}
        void signal(std::string_view, double, std::string_view) override {}
        void event(std::string_view, std::string_view) override {}

        void start_run(std::uint8_t, network::protocol::entity_id) override {}
        void enable_layers(std::span<const std::string>) override {}

        result<std::vector<stream_frame>> finish_step(std::uint64_t, std::uint64_t) override
        {
            return {};
        }

        std::vector<std::string> known_layers() const override
        {
            return {};
        }

    private:
        model::entity_id last_ = 1;
    };
} // namespace avis::driver_host

#endif
