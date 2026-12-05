#ifndef AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_FAKE_WORLD_H
#define AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_FAKE_WORLD_H

// A World for a model's tests (docs/design/05a-driver-host.md §2.1): no process, no network. It's a flat plane
// (make_flat_world) or the tiles of the synthetic test world (make_synthetic_world), with routes and scripted objects,
// and it answers as the World does (02a §6, §7): the same errors, filters, orders and frames. What it leaves out:
//
// - Objects are what a test scripts. Nothing hides them (occlusion and min_visible don't matter), the range isn't
//   limited, and of the noise only the confidence is applied.
// - The tiles aren't welded, as the payloads aren't: ground answers are ground_cache's (05a §5.4).
//
// A test says where the run is: begin_phase, set_registered and set_state, as model_bench does. Copies share the
// meshes, so a run can start on a fresh copy. One thread at a time.

#include "driver_host/model/privileged_world.h"
#include "driver_host/model/request_error.h"
#include "driver_host/model/world_services.h"
#include "driver_host/model_library/ground_cache.h"

#include "avis/geo/cell_id.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::driver_host::model_testing
{
    struct fake_tile
    {
        std::uint8_t lod = geo::leaf_level;
        model::tile_handle handle; // without a key
        std::array<std::shared_ptr<const model::tile_mesh>, 4> meshes; // by tile_filter
    };

    // An object that moves with its velocity and acceleration from its place at time 0
    struct scripted_object
    {
        model::ideal_object object; // at time 0, in the run frame
        std::int64_t from_ns = 0; // there at from_ns <= t < until_ns
        std::int64_t until_ns = std::numeric_limits<std::int64_t>::max();
    };

    // The host setup's (05a §5.2): what's off is refused
    struct privileged_switches
    {
        bool world_geometry = true;
        bool ideal_objects = true;
    };

    // A request a model made. The index goes on from advance to observe, as the host's client counts them; `tile` isn't
    // counted.
    struct request_record
    {
        std::uint64_t step = 0;
        std::uint32_t index = 0;
        std::string name;
        bool answered = true; // not with an error

        bool operator==(const request_record&) const = default;
    };

    class fake_world final : public model::world_services, public model::privileged_world
    {
    public:
        // The description's extent is filled in
        fake_world(model::world_description description, std::vector<fake_tile> tiles);

        // ---- What a test scripts

        // Replaces one of the same name
        void add_route(model::route route);
        // The scenario's: what route() gives without a name
        void assign_route(std::optional<std::string> name)
        {
            assigned_ = std::move(name);
        }
        const std::optional<std::string>& assigned_route() const noexcept
        {
            return assigned_;
        }
        // Without a request, or nullptr
        const model::route* find_route(std::string_view name) const noexcept;

        void add_object(scripted_object object);

        void set_privileged(const privileged_switches switches) noexcept
        {
            switches_ = switches;
        }

        // ---- Where the run is

        // Privileged requests are invalid before it (05a §5.2)
        void set_registered(const bool registered) noexcept
        {
            registered_ = registered;
        }
        // The requests from here on belong to the step
        void begin_phase(std::uint64_t step) noexcept;
        // The latest composed state: k − 1 in advance k, k in observe k
        void set_state(std::uint64_t step, std::int64_t time_ns, const model::pose& vehicle);

        const std::vector<request_record>& requests() const noexcept
        {
            return requests_;
        }
        // The last ideal_objects request, answered or not
        const std::optional<model::ideal_objects_request>& last_ideal_objects_request() const noexcept
        {
            return last_ideal_objects_request_;
        }

        // The ground faces of the tile level, without a request or keys
        std::vector<model::placed_tile> ground_tiles() const;
        const model::world_description& description() const noexcept
        {
            return description_;
        }

        // ---- model::world_services
        result<model::world_description> world_info() override;
        result<std::vector<std::optional<model::ground_sample>>>
            ground(std::span<const Eigen::Vector3d> points) override;
        result<std::vector<model::placed_tile>>
            ground_corridor(std::span<const Eigen::Vector3d> polyline, float width) override;
        result<model::route> route(std::optional<std::string_view> name, bool timed) override;

        // ---- model::privileged_world
        result<std::vector<model::tile_handle>>
            world_geometry(const model::region& region, model::tile_filter filter, std::uint8_t lod) override;
        result<std::shared_ptr<const model::tile_mesh>> tile(const model::tile_handle& handle) override;
        result<model::ideal_objects> ideal_objects(const model::ideal_objects_request& request) override;

    private:
        struct run_state
        {
            std::uint64_t step = 0;
            std::int64_t time_ns = 0;
            model::pose vehicle;
        };

        // Records the request, as answered does
        std::unexpected<error> declined(std::string_view request, model::request_error_kind kind, std::string_view why);
        void answered(std::string_view request);
        // Why a privileged request isn't answered, or nullopt
        std::optional<std::unexpected<error>> gate(std::string_view request, bool switched_on);
        // The tiles of a region, in order
        std::vector<const fake_tile*> tiles_in(const model::region& region, std::uint8_t lod) const;
        model::tile_handle hand_out(const fake_tile& tile, model::tile_filter filter);

        model::world_description description_;
        std::vector<fake_tile> tiles_; // by (tile, lod)
        model_library::ground_cache ground_;
        std::vector<model::route> routes_;
        std::optional<std::string> assigned_;
        std::vector<scripted_object> objects_; // by track id
        privileged_switches switches_;

        bool registered_ = true;
        std::uint64_t step_ = 0;
        std::uint32_t next_index_ = 0;
        std::optional<run_state> state_;
        std::map<std::string, std::shared_ptr<const model::tile_mesh>, std::less<>> handed_out_; // by key
        std::vector<request_record> requests_;
        std::optional<model::ideal_objects_request> last_ideal_objects_request_;
    };

    struct flat_world_options
    {
        geo::cell_id anchor = geo::cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, 16);
        double height = 0.0; // run frame z
        double half_size = 250.0; // m: the tiles that reach into the square around the anchor
        std::string_view ground_class = "road"; // of the class table
    };

    // A plane, level in the run frame, in tiles of the tile level. Its one route, "recorded_drive", is assigned:
    // straight and timed, 150 m east from the origin at 8 m/s.
    fake_world make_flat_world(const flat_world_options& options = {});

    // The synthetic test world (task 18.9): its tiles of every LOD, in the run frame of its anchor, and its pack's
    // routes, with t = 0 at the recorded drive's start. recorded_drive is assigned. Needs a runtime.
    fake_world make_synthetic_world();

    // From `start` along its heading, with a point at most every 5 m, `speed` as the hint, and poses every 10 ms
    model::route straight_route(std::string name, const model::pose& start, double length, double speed);
} // namespace avis::driver_host::model_testing

#endif
