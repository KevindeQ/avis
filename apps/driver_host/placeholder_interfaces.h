#ifndef AVIS_DRIVER_HOST_PLACEHOLDER_INTERFACES_H
#define AVIS_DRIVER_HOST_PLACEHOLDER_INTERFACES_H

// What a model reaches the World and the Workbench through until zenoh_world_client (task 20.5) and belief_publisher
// (task 20.7) exist: every World request fails, and what's written or drawn goes nowhere.

#include "driver_host/model/belief_writer.h"
#include "driver_host/model/debug_draw.h"
#include "driver_host/model/event_sink.h"
#include "driver_host/model/privileged_world.h"
#include "driver_host/model/request_error.h"
#include "driver_host/model/signal_sink.h"
#include "driver_host/model/world_services.h"

namespace avis::driver_host
{
    class placeholder_world final : public model::world_services, public model::privileged_world
    {
    public:
        result<model::world_description> world_info() override
        {
            return unavailable();
        }

        result<std::vector<std::optional<model::ground_sample>>> ground(std::span<const Eigen::Vector3d>) override
        {
            return unavailable();
        }

        result<std::vector<model::placed_tile>> ground_corridor(std::span<const Eigen::Vector3d>, float) override
        {
            return unavailable();
        }

        result<model::route> route(std::optional<std::string_view>, bool) override
        {
            return unavailable();
        }

        result<std::vector<model::tile_handle>>
            world_geometry(const model::region&, model::tile_filter, std::uint8_t) override
        {
            return unavailable();
        }

        result<std::shared_ptr<const model::tile_mesh>> tile(const model::tile_handle&) override
        {
            return unavailable();
        }

        result<model::ideal_objects> ideal_objects(const model::ideal_objects_request&) override
        {
            return unavailable();
        }

    private:
        static std::unexpected<error> unavailable()
        {
            return std::unexpected{ model::make_error(
                model::request_error_kind::failed, "this Driver Host can't make World requests yet (task 20.5)") };
        }
    };

    class placeholder_output final :
        public model::belief_writer,
        public model::debug_draw,
        public model::signal_sink,
        public model::event_sink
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

    private:
        model::entity_id last_ = 1;
    };
} // namespace avis::driver_host

#endif
