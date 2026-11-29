#include "world/run_loader.h"

#include "world/geometry/ground_rule.h"

#include "avis/simulation/random.h"
#include "avis/simulation/run_files_protocol.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/simulation/time.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <set>
#include <string_view>
#include <utility>
#include <variant>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace control = network::protocol::world;
        namespace wh = network::protocol::world_host;

        using control::load_status;

        // The reply being built: the first failure's status and message win, every problem is a diagnostic
        struct load_report
        {
            control::load_reply reply;
            bool failed = false;

            void fail(const load_status status, std::string path, std::string message)
            {
                if (!failed)
                {
                    failed = true;
                    reply.status = status;
                    reply.message = path.empty() ? message : std::format("{}: {}", path, message);
                }
                reply.diagnostics.push_back(
                    { .severity = protocol::severity::error, .path = std::move(path), .message = std::move(message) });
            }

            void warn(std::string path, std::string message)
            {
                reply.diagnostics.push_back(
                    { .severity = protocol::severity::warning,
                      .path = std::move(path),
                      .message = std::move(message) });
            }

            load_outcome finish() &&
            {
                reply.effective_world_setup.clear();
                reply.hosts.clear();
                return { .reply = std::move(reply) };
            }
        };

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return { reinterpret_cast<const char*>(text.data()), text.size() };
        }

        std::string index_path(const std::string_view list, const std::size_t index)
        {
            return std::format("world.{}[{}]", list, index);
        }

        // ---- The setup's own consistency (04 §2.3): the World is the final authority (04 §2.5)

        void check_setup_names(const simulation::world_setup& setup, load_report& report)
        {
            std::set<std::string_view> routes;
            for (std::size_t i = 0; i < setup.routes.size(); ++i)
            {
                const std::string& name = simulation::route_name(setup.routes[i]);
                if (!routes.insert(name).second)
                {
                    report.fail(
                        load_status::invalid_setup,
                        index_path("routes", i) + ".name",
                        std::format("'{}' names another route too", name));
                }
            }
            std::set<std::string_view> spawns;
            for (std::size_t i = 0; i < setup.spawns.size(); ++i)
            {
                const simulation::spawn_point& spawn = setup.spawns[i];
                if (!spawns.insert(spawn.name).second)
                {
                    report.fail(
                        load_status::invalid_setup,
                        index_path("spawns", i) + ".name",
                        std::format("'{}' names another spawn too", spawn.name));
                }
                if (const auto* on_route = std::get_if<simulation::route_spawn>(&spawn.placement))
                {
                    if (!routes.contains(on_route->route))
                    {
                        report.fail(
                            load_status::route_not_found,
                            index_path("spawns", i) + ".on_route",
                            std::format("'{}' isn't a route of the setup", on_route->route));
                    }
                    if (!std::isfinite(on_route->at) || on_route->at < 0.0)
                    {
                        report.fail(
                            load_status::invalid_setup,
                            index_path("spawns", i) + ".at",
                            "must be 0m or more along the route");
                    }
                }
            }
        }

        // ---- The hosts (02 §5.5): scenario order, the index their position

        void
            check_hosts(const control::load_request& request, const simulation::world_setup& setup, load_report& report)
        {
            std::set<std::string_view> ids;
            for (std::size_t i = 0; i < request.hosts.size(); ++i)
            {
                const control::load_host& host = request.hosts[i];
                const std::string path = std::format("hosts[{}]", i);
                if (host.host_id.empty() || !ids.insert(host.host_id).second)
                {
                    report.fail(
                        load_status::invalid_setup,
                        path + ".id",
                        host.host_id.empty() ? std::string{ "a host needs an id" } :
                                               std::format("'{}' names another host too", host.host_id));
                }
                if (host.host_index != i)
                {
                    report.fail(
                        load_status::invalid_setup,
                        path + ".host_index",
                        std::format("is {}, not its position {}", host.host_index, i));
                }
                const bool spawn_found = std::ranges::any_of(
                    setup.spawns, [&](const simulation::spawn_point& spawn) { return spawn.name == host.spawn; });
                if (!spawn_found)
                {
                    report.fail(
                        load_status::spawn_not_found,
                        path + ".spawn",
                        std::format("'{}' isn't a spawn of the world setup", host.spawn));
                }
                if (host.route)
                {
                    const bool route_found = std::ranges::any_of(
                        setup.routes,
                        [&](const simulation::route_definition& route)
                        { return simulation::route_name(route) == *host.route; });
                    if (!route_found)
                    {
                        report.fail(
                            load_status::route_not_found,
                            path + ".route",
                            std::format("'{}' isn't a route of the world setup", *host.route));
                    }
                }
            }
        }

        // ---- The world (04a §6.2): by id, pinned by manifest hash

        std::optional<world_asset::world_asset_pack>
            find_world(const simulation::world_setup& setup, const load_environment& environment, load_report& report)
        {
            const auto location = std::ranges::find(environment.worlds, setup.world.id, &world_location::world_id);
            if (location == environment.worlds.end())
            {
                report.fail(
                    load_status::world_not_found,
                    "world.world.id",
                    std::format("this World has no world '{}'", setup.world.id));
                return std::nullopt;
            }
            auto pack = world_asset::world_asset_pack::open(location->directory);
            if (!pack)
            {
                report.fail(
                    load_status::load_failed,
                    "world.world.id",
                    std::format(
                        "the world '{}' in {} doesn't open: {}",
                        setup.world.id,
                        utf8(location->directory),
                        pack.error().message));
                return std::nullopt;
            }
            const std::uint64_t on_disk = pack->manifest().manifest_hash;
            if (setup.world.manifest_hash && *setup.world.manifest_hash != on_disk)
            {
                report.fail(
                    load_status::world_not_found,
                    "world.world.manifest_hash",
                    std::format(
                        "this World's '{}' has the manifest hash {:016x}, not the pinned {:016x}: the pack changed "
                        "since the setup was pinned",
                        setup.world.id,
                        on_disk,
                        *setup.world.manifest_hash));
                return std::nullopt;
            }
            return std::move(*pack);
        }

        // ---- The window and the run length (04 §2.3, 05 §6.4, 14.1)

        bool resolve_window(
            const control::load_request& request,
            const simulation::world_setup& setup,
            const world_asset::manifest& manifest,
            loaded_run& run,
            load_report& report)
        {
            const world_asset::time_window recorded = manifest.main_drive().window;
            const auto* window = std::get_if<simulation::time_window>(&setup.window);
            if (window == nullptr)
            {
                report.fail(
                    load_status::invalid_setup,
                    "world.window.frames",
                    "a window in frames needs the main drive's reference timeline, which this World doesn't read "
                    "yet: give the window in time");
                return false;
            }
            const std::int64_t length = recorded.end_ns - recorded.start_ns;
            if (window->start.count() < 0 || window->end <= window->start || window->end.count() > length)
            {
                report.fail(
                    load_status::invalid_setup,
                    "world.window",
                    std::format(
                        "must lie within the recorded time, 0 s to {}, and end after it starts",
                        simulation::format_simulation_time(simulation::simulation_duration{ length })));
                return false;
            }
            run.window_start_ns = recorded.start_ns + window->start.count();
            run.window_end_ns = recorded.start_ns + window->end.count();
            const simulation::simulation_duration duration =
                request.duration_ns ? simulation::simulation_duration{ *request.duration_ns } :
                                      window->end - window->start;
            if (duration.count() < 0)
            {
                report.fail(load_status::invalid_setup, "duration", "must not be negative");
                return false;
            }
            run.step_count =
                simulation::step_count_for(duration, simulation::simulation_duration{ request.timestep_ns });
            return true;
        }

        // ---- The run frame (04a §2.3): the first spawn's anchor cell, or the setup's run_anchor

        std::optional<geo::cell_id> run_anchor_cell(
            const simulation::world_setup& setup,
            const world_asset::world_asset_pack& pack,
            const world_asset::route_set* pack_routes,
            load_report& report)
        {
            if (const auto* named = std::get_if<simulation::cell_xyz>(&setup.run_anchor))
            {
                auto cell = geo::cell_id::from_xyz(named->level, named->x, named->y);
                if (!cell || cell->level() != geo::anchor_level)
                {
                    report.fail(
                        load_status::invalid_setup,
                        "world.run_anchor",
                        "must be a level-16 cell such as 16/34311/22477");
                    return std::nullopt;
                }
                return *cell;
            }
            // auto: the anchor cell holding the first spawn. Only a spawn on a pack route is placed independently of
            // the run frame; a pose or a drawn route is given in it, so the world's first anchor cell stands in.
            if (!setup.spawns.empty())
            {
                if (const auto* on_route = std::get_if<simulation::route_spawn>(&setup.spawns.front().placement))
                {
                    const auto definition = std::ranges::find_if(
                        setup.routes,
                        [&](const simulation::route_definition& route)
                        { return simulation::route_name(route) == on_route->route; });
                    if (definition != setup.routes.end() &&
                        std::holds_alternative<simulation::pack_route>(*definition) && pack_routes != nullptr)
                    {
                        if (const world_asset::route* route = pack_routes->find_route(on_route->route))
                        {
                            const world_asset::route_point point = world_asset::route_point_at(*route, on_route->at);
                            return geo::owning_tile(point.position, route->anchor, geo::anchor_level);
                        }
                    }
                }
            }
            const auto& anchors = pack.manifest().cell_versions;
            if (anchors.empty())
            {
                report.fail(load_status::load_failed, "world.run_anchor", "the world has no anchor cell");
                return std::nullopt;
            }
            return anchors.front().anchor;
        }

        // ---- The ground (D-222)

        // The topmost ground under (x, y): a cast from above the world down through all of it
        result<wh::ground_sample>
            topmost_ground(tile_source& tiles, const scene::aabb& bounds, const double x, const double y)
        {
            const double top = static_cast<double>(bounds.maximum.z()) + 1.0;
            const double depth = top - static_cast<double>(bounds.minimum.z()) + 1.0;
            const geometry::ground_rule rule{ tiles, { .h_up_m = 0.0, .h_down_m = depth } };
            return rule.answer(Eigen::Vector3d{ x, y, top });
        }

        // The setup's routes in the run frame: pack routes carried over, drawn routes on the topmost ground
        bool resolve_routes(
            const simulation::world_setup& setup,
            const world_asset::route_set* pack_routes,
            const geo::run_frame& frame,
            tile_source& tiles,
            const scene::aabb& bounds,
            loaded_run& run,
            load_report& report)
        {
            for (std::size_t i = 0; i < setup.routes.size(); ++i)
            {
                const std::string path = index_path("routes", i);
                if (const auto* from_pack = std::get_if<simulation::pack_route>(&setup.routes[i]))
                {
                    const world_asset::route* route =
                        pack_routes != nullptr ? pack_routes->find_route(from_pack->name) : nullptr;
                    if (route == nullptr)
                    {
                        report.fail(
                            load_status::route_not_found,
                            path + ".name",
                            std::format("the world has no route '{}'", from_pack->name));
                        continue;
                    }
                    run.routes.push_back(make_run_route(*route, frame, first_world_entity_local + i));
                    continue;
                }
                const auto& drawn = std::get<simulation::drawn_route>(setup.routes[i]);
                world_asset::route route{ .name = drawn.name,
                                          .anchor = frame.anchor,
                                          .speed_hints_mps = drawn.speed_hints };
                for (std::size_t j = 0; j < drawn.points.size(); ++j)
                {
                    const auto& [x, y] = drawn.points[j];
                    auto ground = topmost_ground(tiles, bounds, x, y);
                    if (!ground)
                    {
                        report.fail(
                            load_status::load_failed, std::format("{}.points[{}]", path, j), ground.error().message);
                        return false;
                    }
                    if (ground->no_ground)
                    {
                        report.fail(
                            load_status::invalid_setup,
                            std::format("{}.points[{}]", path, j),
                            std::format("there's no ground at ({}, {})", x, y));
                        continue;
                    }
                    route.points.emplace_back(x, y, ground->height);
                }
                if (route.points.size() < 2)
                {
                    report.fail(load_status::invalid_setup, path + ".points", "a route needs at least two points");
                }
                run.routes.push_back(make_run_route(std::move(route), frame, first_world_entity_local + i, true));
            }
            run.next_entity_local = first_world_entity_local + setup.routes.size();
            return !report.failed;
        }

        // ---- Spawns (05 §6.2)

        protocol::pose
            pose_on_ground(const wh::ground_sample& ground, const Eigen::Vector2d& xy, const Eigen::Vector3d& heading)
        {
            const Eigen::Vector3d normal = ground.normal.cast<double>().normalized();
            return { .position = { xy.x(), xy.y(), ground.height },
                     .orientation = orientation_on_ground(heading, normal).cast<float>() };
        }

        std::optional<protocol::pose> resolve_spawn(
            const simulation::world_setup& setup,
            const std::size_t index,
            const loaded_run& run,
            tile_source& tiles,
            const scene::aabb& bounds,
            load_report& report)
        {
            const simulation::spawn_point& spawn = setup.spawns[index];
            const std::string path = index_path("spawns", index);
            const auto no_ground = [&](const double x, const double y)
            {
                report.fail(
                    load_status::invalid_setup,
                    path,
                    std::format("there's no ground under the spawn at ({}, {})", x, y));
                return std::nullopt;
            };

            if (const auto* on_route = std::get_if<simulation::route_spawn>(&spawn.placement))
            {
                const run_route* route = find_route(run.routes, on_route->route);
                if (route == nullptr)
                {
                    return std::nullopt; // reported with the route
                }
                const double length = route->length_m;
                if (on_route->at > length)
                {
                    report.fail(
                        load_status::invalid_setup,
                        path + ".at",
                        std::format(
                            "{} m is past the end of '{}', {} m long", on_route->at, route->route.name, length));
                    return std::nullopt;
                }
                const world_asset::route_point point = world_asset::route_point_at(route->route, on_route->at);
                auto ground = geometry::ground_rule{ tiles }.answer(point.position);
                if (!ground)
                {
                    report.fail(load_status::load_failed, path, ground.error().message);
                    return std::nullopt;
                }
                if (ground->no_ground)
                {
                    return no_ground(point.position.x(), point.position.y());
                }
                return pose_on_ground(*ground, point.position.head<2>(), point.tangent);
            }

            const simulation::setup_pose& pose = std::get<simulation::pose_spawn>(spawn.placement).pose;
            auto ground = pose.z ? geometry::ground_rule{ tiles }.answer(Eigen::Vector3d{ pose.x, pose.y, *pose.z }) :
                                   topmost_ground(tiles, bounds, pose.x, pose.y);
            if (!ground)
            {
                report.fail(load_status::load_failed, path, ground.error().message);
                return std::nullopt;
            }
            if (ground->no_ground)
            {
                return no_ground(pose.x, pose.y);
            }
            const double yaw = pose.yaw.radians();
            return pose_on_ground(*ground, { pose.x, pose.y }, { std::cos(yaw), std::sin(yaw), 0.0 });
        }

        // ---- Actors (05 §6.1, 04 §2.3)

        // The setup's added actors: a stationary box standing upright at its yaw, its pose the bottom's centre, so the
        // box's centre is half its height above it. Without a height it stands on the topmost ground; with one, the
        // ground rule there gives its height offset (none without ground).
        std::vector<placed_actor> place_added_actors(
            const simulation::world_setup& setup,
            tile_source& tiles,
            const scene::aabb& bounds,
            load_report& report,
            const world_asset::class_table& classes = world_asset::avis_class_table())
        {
            std::vector<placed_actor> placed;
            for (std::size_t i = 0; i < setup.actors.added.size(); ++i)
            {
                const simulation::added_actor& added = setup.actors.added[i];
                const std::string path = std::format("world.actors.added[{}]", i);
                const world_asset::class_info* info = classes.find(added.class_name);
                if (info == nullptr)
                {
                    report.fail(
                        load_status::invalid_setup,
                        path + ".class",
                        std::format("the class table has no class '{}'", added.class_name));
                    continue;
                }
                if (std::ranges::any_of(added.extent, [](const double e) { return !(e > 0.0) || !std::isfinite(e); }))
                {
                    report.fail(load_status::invalid_setup, path + ".extent", "every extent must be positive");
                    continue;
                }
                const simulation::setup_pose& pose = added.pose;
                double bottom = 0.0;
                double height_offset = 0.0;
                if (pose.z)
                {
                    bottom = *pose.z;
                    auto ground = geometry::ground_rule{ tiles }.answer(Eigen::Vector3d{ pose.x, pose.y, bottom });
                    if (!ground)
                    {
                        report.fail(load_status::load_failed, path, ground.error().message);
                        continue;
                    }
                    if (!ground->no_ground)
                    {
                        height_offset = bottom - ground->height;
                    }
                }
                else
                {
                    auto ground = topmost_ground(tiles, bounds, pose.x, pose.y);
                    if (!ground)
                    {
                        report.fail(load_status::load_failed, path, ground.error().message);
                        continue;
                    }
                    if (ground->no_ground)
                    {
                        report.fail(
                            load_status::invalid_setup,
                            path + ".pose",
                            std::format("there's no ground under the actor at ({}, {})", pose.x, pose.y));
                        continue;
                    }
                    bottom = ground->height;
                }
                const Eigen::Vector3f extent{ static_cast<float>(added.extent[0]),
                                              static_cast<float>(added.extent[1]),
                                              static_cast<float>(added.extent[2]) };
                placed.push_back(
                    { .actor_class = info->id,
                      .extent = extent,
                      .pose = { .translation = { pose.x, pose.y, bottom + 0.5 * added.extent[2] },
                                .rotation = Eigen::Quaterniond{ Eigen::AngleAxisd{ pose.yaw.radians(),
                                                                                   Eigen::Vector3d::UnitZ() } } },
                      .height_offset_m = static_cast<float>(height_offset) });
            }
            return placed;
        }
    } // namespace

    const run_route* loaded_run::assigned_route(const std::size_t index) const noexcept
    {
        if (index >= hosts.size() || !hosts[index].request.route)
        {
            return nullptr;
        }
        return find_route(routes, *hosts[index].request.route);
    }

    control::step_status completed_step_status(const std::uint64_t step, const std::uint64_t step_count) noexcept
    {
        return step + 1 >= step_count ? control::step_status::end_of_data : control::step_status::ok;
    }

    protocol::entity_id vehicle_entity(const std::uint8_t host_index) noexcept
    {
        return protocol::make_entity_id(protocol::entity_source::world, 0, std::uint64_t{ 1 } + host_index);
    }

    protocol::run_frame to_protocol(const geo::run_frame& frame, const double epoch)
    {
        return { .anchor_cell = frame.anchor.value(),
                 .origin_wgs84 = { frame.origin_wgs84.latitude_deg,
                                   frame.origin_wgs84.longitude_deg,
                                   frame.origin_wgs84.height_m },
                 .datum = { .realisation = 0, .epoch = frame.datum.epoch }, // 0: ITRF2020, the only one
                 .epoch = epoch };
    }

    protocol::sun sun_at(const double azimuth_rad, const double elevation_rad) noexcept
    {
        const double horizontal = std::cos(elevation_rad);
        const Eigen::Vector3d direction{ horizontal * std::sin(azimuth_rad),
                                         horizontal * std::cos(azimuth_rad),
                                         std::sin(elevation_rad) };
        return { .direction = direction.cast<float>() };
    }

    Eigen::Quaterniond orientation_on_ground(const Eigen::Vector3d& heading, const Eigen::Vector3d& normal)
    {
        const Eigen::Vector3d z = normal.normalized();
        Eigen::Vector3d x = heading - heading.dot(z) * z;
        if (x.squaredNorm() < 1e-18)
        {
            x = Eigen::Vector3d::UnitX() - z.x() * z;
        }
        x.normalize();
        Eigen::Matrix3d axes;
        axes.col(0) = x;
        axes.col(1) = z.cross(x);
        axes.col(2) = z;
        return Eigen::Quaterniond{ axes }.normalized();
    }

    load_outcome load_run(
        const control::load_request& request,
        const load_environment& environment,
        tile_residency& residency,
        tile_source& tiles)
    {
        load_report report;
        if (request.timestep_ns <= 0)
        {
            report.fail(load_status::invalid_setup, "timestep", "must be a positive duration");
            return std::move(report).finish();
        }

        // 1. The setup, and the world it pins
        simulation::load_result<simulation::world_setup> parsed =
            simulation::parse_world_setup(request.world_setup, "world setup", "world");
        for (const simulation::diagnostic& d : parsed.diagnostics)
        {
            protocol::diagnostic converted = simulation::to_protocol(d);
            if (converted.severity == protocol::severity::error)
            {
                report.fail(load_status::invalid_setup, std::move(converted.path), std::move(converted.message));
            }
            else
            {
                report.reply.diagnostics.push_back(std::move(converted));
            }
        }
        if (!parsed.value)
        {
            if (!report.failed)
            {
                report.fail(load_status::invalid_setup, "world", "the world setup doesn't parse");
            }
            return std::move(report).finish();
        }
        const simulation::world_setup& setup = *parsed.value;
        check_setup_names(setup, report);
        if (report.failed)
        {
            return std::move(report).finish();
        }
        std::optional<world_asset::world_asset_pack> pack = find_world(setup, environment, report);
        if (!pack)
        {
            return std::move(report).finish();
        }

        // 2. The GPU: every load is refused without ray tracing (A-87)
        if (!environment.gpu_supported)
        {
            report.fail(
                load_status::gpu_unsupported,
                "",
                std::format(
                    "this World's GPU can't run sensors: {}",
                    environment.gpu_missing.empty() ? "it lacks DXR 1.1" : environment.gpu_missing));
            return std::move(report).finish();
        }

        check_hosts(request, setup, report);
        loaded_run run{ .setup = setup,
                        .manifest = pack->manifest(),
                        .timestep_ns = request.timestep_ns,
                        .random_seed = request.random_seed };
        resolve_window(request, setup, pack->manifest(), run, report);
        if (report.failed)
        {
            return std::move(report).finish();
        }

        // The pack's routes, when the setup uses any
        std::optional<world_asset::route_set> pack_routes;
        const bool uses_pack_routes = std::ranges::any_of(
            setup.routes,
            [](const simulation::route_definition& route)
            { return std::holds_alternative<simulation::pack_route>(route); });
        if (uses_pack_routes)
        {
            auto routes = pack->read_routes();
            if (!routes)
            {
                report.fail(load_status::load_failed, "world.routes", routes.error().message);
                return std::move(report).finish();
            }
            pack_routes = std::move(*routes);
        }

        // 3. The run frame
        const std::optional<geo::cell_id> anchor =
            run_anchor_cell(setup, *pack, pack_routes ? &*pack_routes : nullptr, report);
        if (!anchor)
        {
            return std::move(report).finish();
        }
        auto frame = geo::make_run_frame(*anchor, pack->manifest().datum);
        if (!frame)
        {
            report.fail(load_status::load_failed, "world.run_anchor", frame.error().message);
            return std::move(report).finish();
        }
        run.frame = *frame;
        run.protocol_frame = to_protocol(run.frame, pack->manifest().main_drive().epoch);
        if (request.sun_override)
        {
            run.sun = sun_at(request.sun_override->azimuth, request.sun_override->elevation);
        }
        else
        {
            const world_asset::sun_position& recorded = pack->manifest().main_drive().sun;
            constexpr double degree = std::numbers::pi / 180.0;
            run.sun = sun_at(recorded.azimuth_deg * degree, recorded.elevation_deg * degree);
        }

        // 4. The actors, then the world in the store in that frame (a restart keeps its tiles), and the routes on it
        const world_asset::manifest& manifest = run.manifest;
        std::optional<world_asset::actor_set> world_actors;
        if (manifest.has(world_asset::pack_capability::recorded_actors) ||
            manifest.has(world_asset::pack_capability::stationary_actors))
        {
            auto actors = pack->read_actors();
            if (!actors)
            {
                report.fail(load_status::load_failed, "world.actors", actors.error().message);
                return std::move(report).finish();
            }
            world_actors = std::move(*actors);
        }
        const scene::aabb bounds = world_asset::world_bounds(*pack, run.frame);
        run.pack = std::make_shared<const world_asset::world_asset_pack>(std::move(*pack));
        residency.open(run.pack, run.frame);
        if (!resolve_routes(setup, pack_routes ? &*pack_routes : nullptr, run.frame, tiles, bounds, run, report))
        {
            return std::move(report).finish();
        }

        // The actors: the world's as the setup keeps them, on the run's clock, and the setup's added ones
        const std::vector<placed_actor> added = place_added_actors(setup, tiles, bounds, report);
        if (report.failed)
        {
            return std::move(report).finish();
        }
        run.actors = actor_track_player{ world_actors ? &*world_actors : nullptr,
                                         added,
                                         run.frame,
                                         { .recorded = setup.actors.recorded,
                                           .stationary = setup.actors.stationary == simulation::stationary_actors::keep,
                                           .window_start_ns = run.window_start_ns,
                                           .first_entity_local = run.next_entity_local } };
        run.next_entity_local = run.actors.next_entity_local();

        // 5. Each host's spawn as its initial state, and its vehicle's entity id
        std::map<std::string, protocol::pose, std::less<>> spawned;
        for (const control::load_host& host : request.hosts)
        {
            const auto spawn = std::ranges::find(setup.spawns, host.spawn, &simulation::spawn_point::name);
            const auto index = static_cast<std::size_t>(spawn - setup.spawns.begin());
            auto found = spawned.find(host.spawn);
            if (found == spawned.end())
            {
                const std::optional<protocol::pose> pose = resolve_spawn(setup, index, run, tiles, bounds, report);
                if (!pose)
                {
                    continue;
                }
                if (const double distance = geo::distance_from_run_anchor(pose->position);
                    distance > geo::run_frame_warning_distance_m)
                {
                    report.warn(
                        index_path("spawns", index),
                        std::format(
                            "is {:.1f} km from the run anchor's centre: beyond 10 km, \"up\" is off by more than "
                            "0.09°; set run_anchor nearer",
                            distance / 1000.0));
                }
                found = spawned.emplace(host.spawn, *pose).first;
            }
            run.hosts.push_back(
                { .request = host,
                  .vehicle = vehicle_entity(host.host_index),
                  .group = run.groups.add(host.visibility_group.empty() ? "shared" : host.visibility_group),
                  .initial_state = { .simulation_time_ns = 0, .pose = found->second },
                  .seed = simulation::host_seed(request.random_seed, host.host_id) });
        }
        if (report.failed)
        {
            return std::move(report).finish();
        }

        // The reply: the effective setup pins what this load used
        simulation::world_setup effective = setup;
        effective.world.manifest_hash = manifest.manifest_hash;
        effective.run_anchor = simulation::cell_xyz{ .level = anchor->level(), .x = anchor->x(), .y = anchor->y() };
        report.reply.status = load_status::ok;
        report.reply.effective_world_setup = simulation::format_world_setup(effective);
        report.reply.run_frame = run.protocol_frame;
        report.reply.step_count = run.step_count;
        for (const run_host& host : run.hosts)
        {
            report.reply.hosts.push_back(
                { .host_id = host.request.host_id,
                  .vehicle_entity = host.vehicle,
                  .initial_state = host.initial_state });
        }
        return { .reply = std::move(report.reply), .run = std::move(run) };
    }
} // namespace avis::world
