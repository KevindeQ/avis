#include "driver_host/model_testing/fake_world.h"

#include "driver_host/model_conversions.h"
#include "world/routes.h"
#include "world/synthetic_world.h"

#include "avis/geo/frames.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/tile_payload.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <set>
#include <variant>

namespace avis::driver_host::model_testing
{
    namespace
    {
        namespace wh = network::protocol::world_host;
        using model::request_error_kind;

        constexpr std::array all_filters{ model::tile_filter::ground,
                                          model::tile_filter::drivable,
                                          model::tile_filter::obstacle,
                                          model::tile_filter::all };

        constexpr std::size_t index_of(const model::tile_filter filter) noexcept
        {
            return static_cast<std::size_t>(filter);
        }

        // ---- Regions: the World's rule (world/requests/tile_handles.cpp), checked against it by the tests

        struct horizontal_box
        {
            Eigen::Vector2d minimum = Eigen::Vector2d::Constant(std::numeric_limits<double>::infinity());
            Eigen::Vector2d maximum = Eigen::Vector2d::Constant(-std::numeric_limits<double>::infinity());
        };

        horizontal_box box_in_run(const model::tile_handle& handle)
        {
            horizontal_box box;
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d point{ (corner & 1) != 0 ? handle.bounds_max.x() : handle.bounds_min.x(),
                                             (corner & 2) != 0 ? handle.bounds_max.y() : handle.bounds_min.y(),
                                             (corner & 4) != 0 ? handle.bounds_max.z() : handle.bounds_min.z() };
                const Eigen::Vector2d run = handle.anchor_to_run.apply(point).head<2>();
                box.minimum = box.minimum.cwiseMin(run);
                box.maximum = box.maximum.cwiseMax(run);
            }
            return box;
        }

        double point_to_box(const Eigen::Vector2d& point, const horizontal_box& box)
        {
            return (point.cwiseMax(box.minimum).cwiseMin(box.maximum) - point).norm();
        }

        double point_to_segment(const Eigen::Vector2d& point, const Eigen::Vector2d& a, const Eigen::Vector2d& b)
        {
            const Eigen::Vector2d along = b - a;
            const double length = along.squaredNorm();
            const double t = length > 0.0 ? std::clamp((point - a).dot(along) / length, 0.0, 1.0) : 0.0;
            return (point - (a + t * along)).norm();
        }

        bool crosses(const horizontal_box& box, const Eigen::Vector2d& a, const Eigen::Vector2d& b)
        {
            double enter = 0.0;
            double leave = 1.0;
            for (int axis = 0; axis < 2; ++axis)
            {
                const double along = b[axis] - a[axis];
                if (along == 0.0)
                {
                    if (a[axis] < box.minimum[axis] || a[axis] > box.maximum[axis])
                    {
                        return false;
                    }
                    continue;
                }
                const double first = (box.minimum[axis] - a[axis]) / along;
                const double second = (box.maximum[axis] - a[axis]) / along;
                enter = std::max(enter, std::min(first, second));
                leave = std::min(leave, std::max(first, second));
            }
            return enter <= leave;
        }

        double segment_to_box(const Eigen::Vector2d& a, const Eigen::Vector2d& b, const horizontal_box& box)
        {
            if (crosses(box, a, b))
            {
                return 0.0;
            }
            double distance = std::min(point_to_box(a, box), point_to_box(b, box));
            for (int corner = 0; corner < 4; ++corner)
            {
                const Eigen::Vector2d point{ (corner & 1) != 0 ? box.maximum.x() : box.minimum.x(),
                                             (corner & 2) != 0 ? box.maximum.y() : box.minimum.y() };
                distance = std::min(distance, point_to_segment(point, a, b));
            }
            return distance;
        }

        bool meets(const model::region& region, const horizontal_box& box)
        {
            if (const auto* circle = std::get_if<model::circle>(&region))
            {
                return point_to_box(circle->centre.head<2>(), box) <= static_cast<double>(circle->radius);
            }
            const auto& corridor = std::get<model::corridor>(region);
            const double half = 0.5 * static_cast<double>(corridor.width);
            for (std::size_t i = 0; i < corridor.polyline.size(); ++i)
            {
                const Eigen::Vector2d a = corridor.polyline[i].head<2>();
                const Eigen::Vector2d b = corridor.polyline[std::min(i + 1, corridor.polyline.size() - 1)].head<2>();
                if (segment_to_box(a, b, box) <= half)
                {
                    return true;
                }
            }
            return false;
        }

        bool is_amount(const float value) noexcept
        {
            return std::isfinite(value) && value >= 0.0f;
        }

        // What's wrong with a region, or empty
        std::string_view problem_of(const model::region& region)
        {
            if (const auto* circle = std::get_if<model::circle>(&region))
            {
                if (!circle->centre.allFinite())
                {
                    return "region.centre: must be finite";
                }
                return is_amount(circle->radius) ? "" : "region.radius: must be a distance";
            }
            const auto& corridor = std::get<model::corridor>(region);
            if (corridor.polyline.empty() ||
                !std::ranges::all_of(corridor.polyline, [](const Eigen::Vector3d& point) { return point.allFinite(); }))
            {
                return "corridor.polyline: must have points, all finite";
            }
            return is_amount(corridor.width) ? "" : "corridor.width: must be a distance";
        }

        std::string_view problem_of(const model::ideal_objects_request& request)
        {
            if (request.origin &&
                (!request.origin->position.allFinite() || !request.origin->orientation.coeffs().allFinite()))
            {
                return "origin: must be a finite pose";
            }
            if (request.range && !is_amount(*request.range))
            {
                return "range: must be a distance";
            }
            if (!is_amount(request.min_visible) || request.min_visible > 1.0f)
            {
                return "min_visible: must be between 0 and 1";
            }
            if (const auto& noise = request.noise;
                noise && (!is_amount(noise->position_stddev) || !is_amount(noise->yaw_stddev) ||
                          !is_amount(noise->size_bias_stddev) || !is_amount(noise->dropout_probability) ||
                          noise->dropout_probability > 1.0f))
            {
                return "noise: every deviation must be finite and not negative, the dropout probability at most 1";
            }
            return "";
        }

        model::world_description describe(std::string name, const geo::run_frame& frame)
        {
            model::world_description description{ .name = std::move(name),
                                                  .provenance = "model_testing",
                                                  .run_frame = frame,
                                                  .anchor_level = geo::anchor_level,
                                                  .tile_level = geo::leaf_level,
                                                  .coarsest_lod_level = geo::coarsest_lod_level };
            const world_asset::class_table& table = world_asset::avis_class_table();
            const auto slope_limit = static_cast<float>(table.slope_limit_deg() * std::numbers::pi / 180.0);
            for (const world_asset::class_info& info : table.classes())
            {
                description.classes.push_back(
                    { .id = info.id,
                      .name = std::string{ info.name },
                      .ground = info.ground,
                      .drivable = info.drivable,
                      .slope_limit = slope_limit });
                if (info.default_friction)
                {
                    description.materials.push_back(
                        { .class_id = info.id,
                          .friction = static_cast<float>(*info.default_friction),
                          .rolling_resistance = static_cast<float>(info.default_rolling_resistance.value_or(0.0)) });
                }
            }
            return description;
        }
    } // namespace

    fake_world::fake_world(model::world_description description, std::vector<fake_tile> tiles) :
        description_{ std::move(description) },
        tiles_{ std::move(tiles) },
        ground_{ description_ }
    {
        std::ranges::sort(tiles_, {}, [](const fake_tile& tile) { return std::pair{ tile.handle.tile, tile.lod }; });
        description_.extent.clear();
        for (const fake_tile& tile : tiles_)
        {
            if (tile.lod == geo::leaf_level)
            {
                description_.extent.push_back(tile.handle.tile);
            }
        }
        ground_.add(ground_tiles());
    }

    // ---- What a test scripts

    void fake_world::add_route(model::route route)
    {
        std::erase_if(routes_, [&](const model::route& other) { return other.name == route.name; });
        routes_.push_back(std::move(route));
    }

    const model::route* fake_world::find_route(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::find(routes_, name, &model::route::name);
        return found != routes_.end() ? &*found : nullptr;
    }

    void fake_world::add_object(scripted_object object)
    {
        const auto place = std::ranges::upper_bound(
            objects_, object.object.track_id, {}, [](const scripted_object& other) { return other.object.track_id; });
        objects_.insert(place, std::move(object));
    }

    // ---- Where the run is

    void fake_world::begin_phase(const std::uint64_t step) noexcept
    {
        if (step != step_)
        {
            step_ = step;
            next_index_ = 0;
        }
    }

    void fake_world::set_state(const std::uint64_t step, const std::int64_t time_ns, const model::pose& vehicle)
    {
        state_ = run_state{ .step = step, .time_ns = time_ns, .vehicle = vehicle };
    }

    std::vector<model::placed_tile> fake_world::ground_tiles() const
    {
        std::vector<model::placed_tile> placed;
        for (const fake_tile& tile : tiles_)
        {
            if (tile.lod == geo::leaf_level)
            {
                placed.push_back({ .handle = tile.handle, .mesh = tile.meshes[index_of(model::tile_filter::ground)] });
            }
        }
        return placed;
    }

    // ---- The requests

    std::unexpected<error>
        fake_world::declined(const std::string_view request, const request_error_kind kind, const std::string_view why)
    {
        requests_.push_back(
            { .step = step_, .index = next_index_++, .name = std::string{ request }, .answered = false });
        return std::unexpected{ make_error(kind, std::format("{}: {}", request, why)) };
    }

    void fake_world::answered(const std::string_view request)
    {
        requests_.push_back({ .step = step_, .index = next_index_++, .name = std::string{ request } });
    }

    std::optional<std::unexpected<error>> fake_world::gate(const std::string_view request, const bool switched_on)
    {
        if (!registered_)
        {
            return declined(request, request_error_kind::invalid_request, "the vehicle isn't registered yet");
        }
        if (!switched_on)
        {
            return declined(
                request, request_error_kind::refused, std::format("the host setup switches {} off", request));
        }
        return std::nullopt;
    }

    std::vector<const fake_tile*> fake_world::tiles_in(const model::region& region, const std::uint8_t lod) const
    {
        std::vector<const fake_tile*> found;
        for (const fake_tile& tile : tiles_)
        {
            if (tile.lod == (lod == 0 ? geo::leaf_level : lod) && meets(region, box_in_run(tile.handle)))
            {
                found.push_back(&tile);
            }
        }
        return found;
    }

    model::tile_handle fake_world::hand_out(const fake_tile& tile, const model::tile_filter filter)
    {
        model::tile_handle handle = tile.handle;
        handle.key = std::format("fake/{}/{}/{:016x}/{}", handle.tile.value(), tile.lod, handle.hash, index_of(filter));
        handed_out_.emplace(handle.key, tile.meshes[index_of(filter)]);
        return handle;
    }

    result<model::world_description> fake_world::world_info()
    {
        answered("world_info");
        return description_;
    }

    result<std::vector<std::optional<model::ground_sample>>>
        fake_world::ground(const std::span<const Eigen::Vector3d> points)
    {
        if (!std::ranges::all_of(points, [](const Eigen::Vector3d& point) { return point.allFinite(); }))
        {
            return declined("ground", request_error_kind::invalid_request, "query.points: every point must be finite");
        }
        answered("ground");
        return ground_.ground(points);
    }

    result<std::vector<model::placed_tile>>
        fake_world::ground_corridor(const std::span<const Eigen::Vector3d> polyline, const float width)
    {
        const model::region region =
            model::corridor{ .polyline = { polyline.begin(), polyline.end() }, .width = width };
        if (const std::string_view problem = problem_of(region); !problem.empty())
        {
            return declined("ground_corridor", request_error_kind::invalid_request, problem);
        }
        answered("ground_corridor");
        std::vector<model::placed_tile> placed;
        for (const fake_tile* tile : tiles_in(region, 0))
        {
            placed.push_back(
                { .handle = hand_out(*tile, model::tile_filter::ground),
                  .mesh = tile->meshes[index_of(model::tile_filter::ground)] });
        }
        return placed;
    }

    result<model::route> fake_world::route(const std::optional<std::string_view> name, const bool timed)
    {
        if (!name && !assigned_)
        {
            return declined(
                "route", request_error_kind::not_found, "name: the scenario assigned this host no route: name one");
        }
        const std::string_view wanted = name ? *name : std::string_view{ *assigned_ };
        const model::route* found = find_route(wanted);
        if (found == nullptr)
        {
            return declined(
                "route", request_error_kind::not_found, std::format("name: the run has no route '{}'", wanted));
        }
        answered("route");
        model::route route = *found;
        if (!timed)
        {
            route.poses.clear();
        }
        return route;
    }

    result<std::vector<model::tile_handle>>
        fake_world::world_geometry(const model::region& region, const model::tile_filter filter, const std::uint8_t lod)
    {
        if (auto closed = gate("world_geometry", switches_.world_geometry))
        {
            return *std::move(closed);
        }
        if (lod != 0 && (lod < geo::coarsest_lod_level || lod > geo::leaf_level))
        {
            return declined(
                "world_geometry",
                request_error_kind::invalid_request,
                std::format("lod: must be 0 (the tile level) or {} to {}", geo::coarsest_lod_level, geo::leaf_level));
        }
        if (const std::string_view problem = problem_of(region); !problem.empty())
        {
            return declined("world_geometry", request_error_kind::invalid_request, problem);
        }
        answered("world_geometry");
        std::vector<model::tile_handle> handles;
        for (const fake_tile* tile : tiles_in(region, lod))
        {
            handles.push_back(hand_out(*tile, filter));
        }
        return handles;
    }

    result<std::shared_ptr<const model::tile_mesh>> fake_world::tile(const model::tile_handle& handle)
    {
        if (const auto found = handed_out_.find(handle.key); found != handed_out_.end())
        {
            return found->second;
        }
        return std::unexpected{ make_error(
            request_error_kind::invalid_request,
            std::format("tile: '{}' isn't a key the World handed out in this run", handle.key)) };
    }

    result<model::ideal_objects> fake_world::ideal_objects(const model::ideal_objects_request& request)
    {
        last_ideal_objects_request_ = request;
        if (auto closed = gate("ideal_objects", switches_.ideal_objects))
        {
            return *std::move(closed);
        }
        if (const std::string_view problem = problem_of(request); !problem.empty())
        {
            return declined("ideal_objects", request_error_kind::invalid_request, problem);
        }
        if (!state_)
        {
            return declined("ideal_objects", request_error_kind::failed, "there's no state before step 0's");
        }
        answered("ideal_objects");
        const geo::rigid_transform vehicle{ .translation = state_->vehicle.position,
                                            .rotation = state_->vehicle.orientation };
        const geo::rigid_transform to_frame =
            request.frame == model::object_frame::vehicle ? vehicle.inverse() : geo::rigid_transform{};
        const Eigen::Vector3d origin = request.origin ? request.origin->position : vehicle.translation;

        model::ideal_objects answer{ .step_index = state_->step,
                                     .time_ns = state_->time_ns,
                                     .effective_range = request.range };
        const double t = static_cast<double>(state_->time_ns) * 1e-9;
        for (const scripted_object& scripted : objects_)
        {
            model::ideal_object object = scripted.object;
            if (state_->time_ns < scripted.from_ns || state_->time_ns >= scripted.until_ns ||
                (!request.classes.empty() &&
                 std::ranges::find(request.classes, object.class_id) == request.classes.end()))
            {
                continue;
            }
            const Eigen::Vector3d velocity = object.velocity.cast<double>();
            const Eigen::Vector3d acceleration = object.acceleration.cast<double>();
            const Eigen::Vector3d centre = object.centre + t * velocity + 0.5 * t * t * acceleration;
            if (request.range && (centre - origin).norm() > static_cast<double>(*request.range))
            {
                continue;
            }
            const Eigen::Vector3d heading =
                to_frame.rotation * Eigen::Vector3d{ std::cos(object.yaw), std::sin(object.yaw), 0.0 };
            object.centre = to_frame.apply(centre);
            object.yaw = static_cast<float>(std::atan2(heading.y(), heading.x()));
            object.velocity = (to_frame.rotation * (velocity + t * acceleration)).cast<float>();
            object.acceleration = (to_frame.rotation * acceleration).cast<float>();
            object.confidence = request.noise ? 1.0f - request.noise->dropout_probability : 1.0f;
            answer.objects.push_back(object);
        }
        return answer;
    }

    // ---- The worlds

    model::route straight_route(std::string name, const model::pose& start, const double length, const double speed)
    {
        const Eigen::Vector3d along = start.orientation * Eigen::Vector3d::UnitX();
        model::route route{ .name = std::move(name), .length = length };
        const auto segments = static_cast<int>(std::ceil(length / 5.0));
        for (int i = 0; i <= segments; ++i)
        {
            route.points.emplace_back(start.position + length * i / segments * along);
        }
        route.speed_hints.assign(route.points.size(), static_cast<float>(speed));
        constexpr std::int64_t spacing_ns = 10'000'000;
        for (std::int64_t time_ns = 0; static_cast<double>(time_ns) * 1e-9 * speed <= length; time_ns += spacing_ns)
        {
            const double travelled = static_cast<double>(time_ns) * 1e-9 * speed;
            route.poses.push_back(
                { .time_ns = time_ns,
                  .pose = { .position = start.position + travelled * along, .orientation = start.orientation } });
        }
        return route;
    }

    fake_world make_flat_world(const flat_world_options& options)
    {
        const auto frame = geo::make_run_frame(options.anchor);
        REQUIRE(frame.has_value());
        const world_asset::class_info* ground_class = world_asset::avis_class_table().find(options.ground_class);
        REQUIRE(ground_class != nullptr);
        REQUIRE(ground_class->ground);

        // The cells that reach into the square, found along a grid finer than they are
        constexpr double spacing = 5.0;
        const auto count = static_cast<int>(std::ceil(options.half_size / spacing));
        std::set<geo::cell_id> cells;
        for (int i = -count; i <= count; ++i)
        {
            for (int j = -count; j <= count; ++j)
            {
                cells.insert(geo::owning_tile(Eigen::Vector3d{ i * spacing, j * spacing, 0.0 }, frame->anchor));
            }
        }
        const geo::rigid_transform to_run = geo::anchor_frame(frame->anchor).inverse();
        std::vector<fake_tile> tiles;
        for (const geo::cell_id cell : cells)
        {
            // The cell's corners on the plane. The tile is stored in the run's own frame, whatever its anchor, so the
            // plane is exactly level.
            const std::array<Eigen::Vector3d, 4> in_ecef = geo::tile_corners_ecef(cell);
            std::array<Eigen::Vector3d, 4> corners;
            Eigen::Vector3d origin{ 0.0, 0.0, options.height };
            for (std::size_t i = 0; i < corners.size(); ++i)
            {
                corners[i] = to_run.apply(in_ecef[i]);
                corners[i].z() = options.height;
                origin.head<2>() += 0.25 * corners[i].head<2>();
            }
            model::tile_mesh mesh{ .indices = { 0, 1, 2, 0, 2, 3 },
                                   .face_class = { ground_class->id, ground_class->id },
                                   .face_material = { 0, 0 },
                                   .face_filled = { 0, 0 } };
            fake_tile tile{ .handle = { .tile = cell,
                                        .anchor = frame->anchor,
                                        .hash = cell.value(),
                                        .origin = origin,
                                        .bounds_min = corners[0],
                                        .bounds_max = corners[0] } };
            for (const Eigen::Vector3d& corner : corners)
            {
                mesh.positions.emplace_back((corner - origin).cast<float>());
                tile.handle.bounds_min = tile.handle.bounds_min.cwiseMin(corner);
                tile.handle.bounds_max = tile.handle.bounds_max.cwiseMax(corner);
            }
            const auto whole = std::make_shared<const model::tile_mesh>(std::move(mesh));
            const auto nothing = std::make_shared<const model::tile_mesh>();
            tile.meshes = { whole, ground_class->drivable ? whole : nothing, nothing, whole };
            tiles.push_back(std::move(tile));
        }
        fake_world world{ describe("flat", *frame), std::move(tiles) };
        world.add_route(straight_route("recorded_drive", { .position = { 0.0, 0.0, options.height } }, 150.0, 8.0));
        world.assign_route("recorded_drive");
        return world;
    }

    fake_world make_synthetic_world()
    {
        auto pack = world_asset::world_asset_pack::open(avis::tests::synthetic_directory());
        REQUIRE(pack.has_value());
        REQUIRE(pack->index().size() > 0);
        const auto frame = geo::make_run_frame(pack->index().at(0).anchor);
        REQUIRE(frame.has_value());

        scene::asset_cache cache{ runtime::io_context() };
        std::vector<fake_tile> tiles;
        for (std::size_t i = 0; i < pack->index().size(); ++i)
        {
            const world_asset::tile_entry entry = pack->index().at(i);
            const auto mesh = threading::sync_wait_result(world_asset::load_tile(cache, *pack, entry));
            REQUIRE(mesh.has_value());
            fake_tile tile{ .lod = entry.lod,
                            .handle = { .tile = entry.tile,
                                        .anchor = entry.anchor,
                                        .hash = entry.gltf_hash,
                                        .origin = entry.origin,
                                        .bounds_min = entry.origin + entry.aabb_min.cast<double>(),
                                        .bounds_max = entry.origin + entry.aabb_max.cast<double>(),
                                        .anchor_to_run = geo::anchor_to_run(entry.anchor, frame->anchor) } };
            for (const model::tile_filter filter : all_filters)
            {
                auto payload = from_protocol(world_asset::make_tile_payload(*mesh, to_protocol(filter)));
                REQUIRE(payload.has_value());
                tile.meshes[index_of(filter)] = std::make_shared<const model::tile_mesh>(std::move(*payload));
            }
            tiles.push_back(std::move(tile));
        }
        model::world_description description = describe(pack->manifest().name, *frame);
        for (const world_asset::tile_quality& quality : pack->manifest().tile_quality)
        {
            const auto accuracy = static_cast<float>(quality.absolute_accuracy_m);
            description.accuracies.push_back({ .tile = quality.tile, .horizontal = accuracy, .vertical = accuracy });
        }
        fake_world world{ std::move(description), std::move(tiles) };

        const auto routes = pack->read_routes();
        REQUIRE(routes.has_value());
        for (const world_asset::route& stored : routes->routes)
        {
            const std::array one{ avis::world::make_run_route(stored, *frame, 1) };
            auto route = from_protocol(
                avis::world::answer_route(
                    one,
                    stored.name,
                    wh::route_request{ .timed = true },
                    pack->manifest().main_drive().window.start_ns));
            REQUIRE(route.has_value());
            world.add_route(std::move(*route));
        }
        world.assign_route("recorded_drive");
        return world;
    }
} // namespace avis::driver_host::model_testing
