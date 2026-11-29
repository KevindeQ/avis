#include "driver_host/zenoh_world_client.h"

#include "driver_host/model/request_error.h"
#include "driver_host/model_conversions.h"

#include "avis/log.h"
#include "avis/network/error.h"

#include <format>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;
        using model::request_error_kind;
        using network::keys::world_method;

        std::unexpected<error>
            failed(const request_error_kind kind, const std::string_view what, const std::string_view why)
        {
            return std::unexpected{ model::make_error(kind, std::format("{}: {}", what, why)) };
        }

        // A request without an answer, or with one that can't be read
        std::unexpected<error> unanswered(const std::string_view what, const error& failure)
        {
            const bool answered = failure.domain == error_domain::protocol ||
                                  network::is_error(failure, network::network_error_kind::query_failed);
            return failed(
                answered ? request_error_kind::failed : request_error_kind::unreachable, what, failure.message);
        }

        std::string text_of(const std::vector<protocol::diagnostic>& diagnostics)
        {
            std::string text;
            for (const protocol::diagnostic& d : diagnostics)
            {
                text +=
                    std::format("{}{}{}{}", text.empty() ? "" : "; ", d.path, d.path.empty() ? "" : ": ", d.message);
            }
            return text;
        }

        std::unexpected<error> declined(
            const std::string_view what,
            const wh::request_status status,
            const std::vector<protocol::diagnostic>& diagnostics)
        {
            request_error_kind kind = request_error_kind::failed;
            std::string_view fallback = "the World couldn't answer";
            switch (status)
            {
            case wh::request_status::ok:
            case wh::request_status::failed:
                break;
            case wh::request_status::refused:
                kind = request_error_kind::refused;
                fallback = "the host setup switches it off";
                break;
            case wh::request_status::not_found:
                kind = request_error_kind::not_found;
                fallback = "the World doesn't know it";
                break;
            case wh::request_status::invalid_request:
                kind = request_error_kind::invalid_request;
                fallback = "the request is invalid";
                break;
            }
            const std::string text = text_of(diagnostics);
            return failed(kind, what, text.empty() ? fallback : std::string_view{ text });
        }
    } // namespace

    zenoh_world_client::zenoh_world_client(
        const world_connection& world, tile_payload_cache& tiles, std::string host_id) :
        world_{ &world },
        tiles_{ &tiles },
        host_id_{ std::move(host_id) }
    {}

    void zenoh_world_client::begin_phase(const std::uint64_t step) noexcept
    {
        if (step != step_)
        {
            step_ = step;
            request_index_ = 0;
        }
        request_count_ = 0;
    }

    wh::request_prefix zenoh_world_client::next_prefix()
    {
        ++request_count_;
        return { .host_id = host_id_, .step_index = step_, .request_index = request_index_++ };
    }

    template<typename Reply, typename Request>
    result<Reply>
        zenoh_world_client::ask(const world_method method, const std::string_view what, const Request& request)
    {
        auto reply = world_->ask<Reply>(method, request);
        if (!reply)
        {
            return unanswered(what, reply.error());
        }
        if (reply->status != wh::request_status::ok)
        {
            return declined(what, reply->status, reply->diagnostics);
        }
        if (!reply->diagnostics.empty())
        {
            log::get("driver_host")->debug("{} in step {}: {}", what, step_, text_of(reply->diagnostics));
        }
        return std::move(*reply);
    }

    // ---- World services

    result<model::world_description> zenoh_world_client::world_info()
    {
        auto reply = ask<wh::world_info_reply>(
            world_method::world_info, "world_info", wh::world_info_request{ .prefix = next_prefix() });
        if (!reply)
        {
            return std::unexpected{ std::move(reply).error() };
        }
        auto description = from_protocol(std::move(*reply));
        if (!description)
        {
            return unanswered("world_info", description.error());
        }
        return std::move(*description);
    }

    result<std::vector<std::optional<model::ground_sample>>>
        zenoh_world_client::ground(const std::span<const Eigen::Vector3d> points)
    {
        const auto reply = ask<wh::ground_reply>(
            world_method::ground,
            "ground",
            wh::ground_request{ .prefix = next_prefix(),
                                .query = wh::ground_points{ .points = { points.begin(), points.end() } } });
        if (!reply)
        {
            return std::unexpected{ reply.error() };
        }
        if (reply->samples.size() != points.size())
        {
            return failed(
                request_error_kind::failed,
                "ground",
                std::format("{} answers for {} points", reply->samples.size(), points.size()));
        }
        std::vector<std::optional<model::ground_sample>> samples;
        samples.reserve(reply->samples.size());
        for (const wh::ground_sample& sample : reply->samples)
        {
            samples.push_back(from_protocol(sample));
        }
        return samples;
    }

    result<std::vector<model::placed_tile>>
        zenoh_world_client::ground_corridor(const std::span<const Eigen::Vector3d> polyline, const float width)
    {
        // Without known_keys: the handles are wanted for every tile, and the payloads are cached anyway
        const auto reply = ask<wh::ground_reply>(
            world_method::ground,
            "ground_corridor",
            wh::ground_request{ .prefix = next_prefix(),
                                .query =
                                    wh::ground_corridor{ .corridor = { .polyline = { polyline.begin(), polyline.end() },
                                                                       .width = width } } });
        if (!reply)
        {
            return std::unexpected{ reply.error() };
        }
        auto handles = take("ground_corridor", reply->tiles, reply->anchors, network::keys::tile_filter::ground);
        if (!handles)
        {
            return std::unexpected{ std::move(handles).error() };
        }
        std::vector<model::placed_tile> placed;
        placed.reserve(handles->size());
        for (model::tile_handle& handle : *handles)
        {
            auto mesh = tile(handle);
            if (!mesh)
            {
                return std::unexpected{ std::move(mesh).error() };
            }
            placed.push_back({ .handle = std::move(handle), .mesh = std::move(*mesh) });
        }
        return placed;
    }

    result<model::route> zenoh_world_client::route(const std::optional<std::string_view> name, const bool timed)
    {
        wh::route_request request{ .prefix = next_prefix(), .timed = timed };
        if (name)
        {
            request.name.emplace(*name);
        }
        auto reply = ask<wh::route_reply>(world_method::route, "route", request);
        if (!reply)
        {
            return std::unexpected{ std::move(reply).error() };
        }
        auto route = from_protocol(std::move(*reply));
        if (!route)
        {
            return unanswered("route", route.error());
        }
        return std::move(*route);
    }

    // ---- Privileged requests

    result<std::vector<model::tile_handle>> zenoh_world_client::world_geometry(
        const model::region& region, const model::tile_filter filter, const std::uint8_t lod)
    {
        // Without known_keys here too: the World marks the request when it hands out keys (02a §6.1), and the mark
        // must not depend on the cache
        const network::keys::tile_filter wanted = to_protocol(filter);
        const auto reply = ask<wh::world_geometry_reply>(
            world_method::world_geometry,
            "world_geometry",
            wh::world_geometry_request{
                .prefix = next_prefix(), .region = to_protocol(region), .filter = wanted, .lod = lod });
        if (!reply)
        {
            return std::unexpected{ reply.error() };
        }
        return take("world_geometry", reply->tiles, reply->anchors, wanted);
    }

    result<std::vector<model::tile_handle>> zenoh_world_client::take(
        const std::string_view what,
        const std::span<const wh::tile_handle> tiles,
        const std::span<const protocol::tile_anchor> anchors,
        const network::keys::tile_filter filter)
    {
        auto handles = from_protocol(tiles, anchors);
        if (!handles)
        {
            return unanswered(what, handles.error());
        }
        for (const model::tile_handle& handle : *handles)
        {
            const auto key = network::keys::parse_world_tile(handle.key);
            if (!key || key->world_id != world_->world_id() || key->tile_id != handle.tile.value() ||
                key->hash != handle.hash || key->filter != filter)
            {
                return failed(
                    request_error_kind::failed,
                    what,
                    std::format("'{}' isn't the key of tile {}", handle.key, handle.tile.to_string()));
            }
        }
        for (const model::tile_handle& handle : *handles)
        {
            handed_out_.insert(handle.key);
        }
        return std::move(*handles);
    }

    result<std::shared_ptr<const model::tile_mesh>> zenoh_world_client::tile(const model::tile_handle& handle)
    {
        const auto key = network::keys::parse_world_tile(handle.key);
        if (!key || !handed_out_.contains(handle.key))
        {
            return failed(
                request_error_kind::invalid_request,
                "tile",
                std::format("'{}' isn't a key the World handed out in this run", handle.key));
        }
        auto mesh = tiles_->get(*key, [&] { return world_->fetch(handle.key); });
        if (!mesh)
        {
            return unanswered("tile", mesh.error());
        }
        return mesh;
    }

    result<model::ideal_objects> zenoh_world_client::ideal_objects(const model::ideal_objects_request& request)
    {
        wh::ideal_objects_request wanted = to_protocol(request);
        wanted.prefix = next_prefix();
        const auto reply = ask<wh::ideal_objects_reply>(world_method::ideal_objects, "ideal_objects", wanted);
        if (!reply)
        {
            return std::unexpected{ reply.error() };
        }
        return from_protocol(*reply);
    }
} // namespace avis::driver_host
