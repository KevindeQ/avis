#include "avis/world_asset/routes.h"

#include "yaml_reader.h"

#include "avis/world_asset/error.h"

#include <Eigen/Geometry>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace avis::world_asset
{
    namespace
    {
        constexpr double unit_tolerance = 1e-6;
        constexpr double route_end_tolerance_m = 1e-3; // a spawn's at_m may pass the route's end by this much

        bool valid_name(const std::string_view name) noexcept
        {
            return !name.empty() && std::ranges::all_of(
                                        name,
                                        [](const char c)
                                        {
                                            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                                   (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
                                        });
        }

        class routes_parser : public detail::yaml_reader
        {
        public:
            explicit routes_parser(const std::string_view source) :
                yaml_reader{ source, world_asset_error_kind::routes_invalid }
            {}

            route_set parse(const std::string& text) const
            {
                const YAML::Node root = load(text);
                route_set set;
                set.format_version = format_version(root, routes_format_version, "routes file");

                const YAML::Node routes = sequence(root, "routes", "routes");
                for (std::size_t i = 0; i < routes.size(); ++i)
                {
                    set.routes.push_back(read_route(routes[i], std::format("routes[{}]", i)));
                    const route& added = set.routes.back();
                    if (std::ranges::count(set.routes, added.name, &route::name) > 1)
                    {
                        fail(
                            routes[i],
                            std::format("routes[{}].name", i),
                            std::format("'{}' is listed twice", added.name));
                    }
                }
                std::ranges::sort(set.routes, {}, &route::name);

                const YAML::Node spawns = sequence(root, "spawns", "spawns");
                for (std::size_t i = 0; i < spawns.size(); ++i)
                {
                    set.spawns.push_back(read_spawn(spawns[i], std::format("spawns[{}]", i), set));
                    const spawn& added = set.spawns.back();
                    if (std::ranges::count(set.spawns, added.name, &spawn::name) > 1)
                    {
                        fail(
                            spawns[i],
                            std::format("spawns[{}].name", i),
                            std::format("'{}' is listed twice", added.name));
                    }
                }
                std::ranges::sort(set.spawns, {}, &spawn::name);
                return set;
            }

        private:
            std::string name(const YAML::Node& node, const std::string& path) const
            {
                const YAML::Node value = member(node, "name", path + ".name");
                std::string name = text(value, path + ".name");
                if (!valid_name(name))
                {
                    fail(value, path + ".name", "has characters other than letters, digits, '_', '-' and '.'");
                }
                return name;
            }

            template<int N>
            Eigen::Matrix<double, N, 1> vector(const YAML::Node& node, const std::string& path) const
            {
                sequence(node, path);
                if (node.size() != static_cast<std::size_t>(N))
                {
                    fail(node, path, std::format("has {} numbers, not {}", node.size(), N));
                }
                Eigen::Matrix<double, N, 1> value;
                for (int i = 0; i < N; ++i)
                {
                    value[i] = number(node[static_cast<std::size_t>(i)], std::format("{}[{}]", path, i));
                }
                return value;
            }

            geo::rigid_transform pose(const YAML::Node& node, const std::string& path) const
            {
                const Eigen::Vector3d position =
                    vector<3>(member(node, "position", path + ".position"), path + ".position");
                const YAML::Node orientation_node = member(node, "orientation", path + ".orientation");
                const Eigen::Vector4d wxyz = vector<4>(orientation_node, path + ".orientation");
                if (std::abs(wxyz.norm() - 1.0) > unit_tolerance)
                {
                    fail(
                        orientation_node,
                        path + ".orientation",
                        std::format("isn't a unit quaternion (w, x, y, z): its norm is {}", wxyz.norm()));
                }
                return { .translation = position,
                         .rotation = Eigen::Quaterniond{ wxyz[0], wxyz[1], wxyz[2], wxyz[3] } };
            }

            route read_route(const YAML::Node& node, const std::string& path) const
            {
                map(node, path);
                route route;
                route.name = name(node, path);
                route.anchor = cell(member(node, "anchor", path + ".anchor"), path + ".anchor", geo::anchor_level);

                const YAML::Node points = sequence(node, "points", path + ".points");
                if (points.size() < 2)
                {
                    fail(points, path + ".points", "has fewer than two points");
                }
                for (std::size_t i = 0; i < points.size(); ++i)
                {
                    route.points.push_back(vector<3>(points[i], std::format("{}.points[{}]", path, i)));
                    if (i > 0 && route.points[i] == route.points[i - 1])
                    {
                        fail(points[i], std::format("{}.points[{}]", path, i), "is the point before it");
                    }
                }

                if (const YAML::Node hints = node["speed_hints_mps"]; present(hints))
                {
                    sequence(hints, path + ".speed_hints_mps");
                    if (hints.size() != route.points.size())
                    {
                        fail(
                            hints,
                            path + ".speed_hints_mps",
                            std::format("has {} hints for {} points", hints.size(), route.points.size()));
                    }
                    for (std::size_t i = 0; i < hints.size(); ++i)
                    {
                        route.speed_hints_mps.push_back(
                            number(hints[i], std::format("{}.speed_hints_mps[{}]", path, i), 0.0));
                    }
                }

                if (const YAML::Node timed = node["timed"]; present(timed))
                {
                    sequence(timed, path + ".timed");
                    if (timed.size() < 2)
                    {
                        fail(timed, path + ".timed", "has fewer than two poses");
                    }
                    for (std::size_t i = 0; i < timed.size(); ++i)
                    {
                        const std::string at = std::format("{}.timed[{}]", path, i);
                        map(timed[i], at);
                        const track_sample sample{
                            .time_ns = integer(timed[i], "time_ns", at + ".time_ns"),
                            .pose = pose(timed[i], at),
                        };
                        if (!route.timed.empty() && sample.time_ns <= route.timed.back().time_ns)
                        {
                            fail(timed[i], at + ".time_ns", "doesn't come after the pose before it");
                        }
                        route.timed.push_back(sample);
                    }
                }
                return route;
            }

            spawn read_spawn(const YAML::Node& node, const std::string& path, const route_set& set) const
            {
                map(node, path);
                spawn spawn;
                spawn.name = name(node, path);
                const YAML::Node on_route = node["on_route"];
                const bool has_anchor = present(node["anchor"]);
                if (present(on_route))
                {
                    if (has_anchor || present(node["position"]) || present(node["orientation"]))
                    {
                        fail(node, path, "has both on_route and a pose");
                    }
                    spawn_on_route where{ .route = text(on_route, path + ".on_route") };
                    const route* const route = set.find_route(where.route); // the routes are sorted by now
                    if (route == nullptr)
                    {
                        fail(on_route, path + ".on_route", std::format("'{}' isn't a route of the file", where.route));
                    }
                    const double length = route_length(*route);
                    where.at_m = number(node, "at_m", path + ".at_m", 0.0);
                    if (where.at_m > length + route_end_tolerance_m)
                    {
                        fail(
                            node["at_m"],
                            path + ".at_m",
                            std::format("{} m is past the end of '{}', {} m long", where.at_m, where.route, length));
                    }
                    spawn.where = std::move(where);
                }
                else
                {
                    spawn.where = spawn_pose{
                        .anchor = cell(member(node, "anchor", path + ".anchor"), path + ".anchor", geo::anchor_level),
                        .pose = pose(node, path),
                    };
                }
                if (present(node["speed_mps"]))
                {
                    spawn.speed_mps = number(node, "speed_mps", path + ".speed_mps", 0.0);
                }
                return spawn;
            }
        };

    } // namespace

    const route* route_set::find_route(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::lower_bound(routes, name, {}, &route::name);
        return found != routes.end() && found->name == name ? &*found : nullptr;
    }

    const spawn* route_set::find_spawn(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::lower_bound(spawns, name, {}, &spawn::name);
        return found != spawns.end() && found->name == name ? &*found : nullptr;
    }

    result<route_set> parse_routes(const std::string_view text, const std::string_view source)
    {
        try
        {
            return routes_parser{ source }.parse(std::string{ text });
        }
        catch (const detail::yaml_failure& failure)
        {
            return std::unexpected(failure.error);
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected(make_error(
                world_asset_error_kind::routes_invalid,
                std::format("{}: isn't a valid routes file: {}", source, exception.what())));
        }
    }

    result<route_set> parse_routes(const std::span<const std::byte> bytes, const std::string_view source)
    {
        return parse_routes(std::string_view{ reinterpret_cast<const char*>(bytes.data()), bytes.size() }, source);
    }

    double route_length(const route& route)
    {
        double length = 0.0;
        for (std::size_t i = 1; i < route.points.size(); ++i)
        {
            length += (route.points[i] - route.points[i - 1]).norm();
        }
        return length;
    }

    route_point route_point_at(const route& route, const double distance_m)
    {
        route_point point;
        if (route.points.empty())
        {
            return point;
        }
        const auto hint = [&](const std::size_t index, const double fraction) -> std::optional<double>
        {
            if (route.speed_hints_mps.size() != route.points.size())
            {
                return std::nullopt;
            }
            const double from = route.speed_hints_mps[index];
            return fraction == 0.0 ? from : from + fraction * (route.speed_hints_mps[index + 1] - from);
        };
        if (route.points.size() == 1)
        {
            point.position = route.points.front();
            point.speed_hint_mps =
                route.speed_hints_mps.empty() ? std::nullopt : std::optional{ route.speed_hints_mps.front() };
            return point;
        }

        const std::size_t last_segment = route.points.size() - 2;
        double start = 0.0; // the distance at which the segment begins
        for (std::size_t segment = 0; segment <= last_segment; ++segment)
        {
            const Eigen::Vector3d step = route.points[segment + 1] - route.points[segment];
            const double length = step.norm();
            point.segment = segment;
            point.tangent = step / length;
            if (segment == last_segment || distance_m < start + length)
            {
                if (distance_m <= start)
                {
                    point.position = route.points[segment]; // 0, or below it: the first point exactly
                    point.speed_hint_mps = hint(segment, 0.0);
                }
                else if (distance_m >= start + length)
                {
                    point.position = route.points[segment + 1]; // the length, or past it: the last point exactly
                    point.speed_hint_mps = hint(segment, 1.0);
                }
                else
                {
                    const double fraction = (distance_m - start) / length;
                    point.position = route.points[segment] + fraction * step;
                    point.speed_hint_mps = hint(segment, fraction);
                }
                return point;
            }
            start += length;
        }
        return point;
    }

    route to_run_frame(const route& route, const geo::run_frame& frame)
    {
        world_asset::route moved = route;
        if (route.anchor == frame.anchor)
        {
            return moved;
        }
        const geo::rigid_transform transform = geo::anchor_to_run(route.anchor, frame.anchor);
        for (Eigen::Vector3d& point : moved.points)
        {
            point = transform.apply(point);
        }
        for (track_sample& sample : moved.timed)
        {
            sample.pose = transform * sample.pose;
        }
        moved.anchor = frame.anchor;
        return moved;
    }

    spawn to_run_frame(const spawn& spawn, const geo::run_frame& frame)
    {
        world_asset::spawn moved = spawn;
        if (auto* const pose = std::get_if<spawn_pose>(&moved.where); pose != nullptr && pose->anchor != frame.anchor)
        {
            pose->pose = geo::anchor_to_run(pose->anchor, frame.anchor) * pose->pose;
            pose->anchor = frame.anchor;
        }
        return moved;
    }
} // namespace avis::world_asset
