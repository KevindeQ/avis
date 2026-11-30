#include "world/requests/request_server.h"

#include "world/requests/ideal_objects.h"
#include "world/requests/privilege_gate.h"
#include "world/requests/world_services.h"

#include "avis/log.h"
#include "avis/network/key_expressions.h"

#include <algorithm>
#include <array>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace keys = network::keys;
        namespace wh = network::protocol::world_host;

        // Replies from here on go through shared memory: tiles, assets and captures
        constexpr std::size_t shared_reply_size = std::size_t{ 64 } << 10;

        constexpr std::array<std::string_view, 3> services{ "world_info", "ground", "route" };
        constexpr std::array<std::string_view, 2> privileged{ "world_geometry", "ideal_objects" };
    } // namespace

    std::vector<std::string> world_service_names()
    {
        return { services.begin(), services.end() };
    }

    std::vector<std::string> privileged_request_names()
    {
        return { privileged.begin(), privileged.end() };
    }

    // ---- The handlers

    template<typename Handler>
    Handler* world_requests::own(std::unique_ptr<Handler> handler)
    {
        Handler* const raw = handler.get();
        handlers_.push_back(std::move(handler));
        return raw;
    }

    void world_requests::add(
        const bool session_scoped,
        request_handler* const handler,
        std::function<result<std::string>(std::string_view)> key)
    {
        endpoints_.push_back({ .session_scoped = session_scoped, .key = std::move(key), .handler = handler });
    }

    world_requests::world_requests(const request_dependencies& dependencies) :
        packs_{ *dependencies.run, dependencies.worlds }
    {
        run_access& run = *dependencies.run;
        request_journal& journal = *dependencies.journal;
        const std::string& world_id = dependencies.world_id;
        const auto rpc = [&](const keys::world_method method)
        {
            return [world_id, method](const std::string_view session)
            { return keys::session_world_rpc(session, world_id, method); };
        };
        add(true,
            own(std::make_unique<world_info_handler>(run, dependencies.ground)),
            rpc(keys::world_method::world_info));
        add(true,
            own(std::make_unique<ground_handler>(run, *dependencies.tiles, world_id, dependencies.ground)),
            rpc(keys::world_method::ground));
        add(true, own(std::make_unique<route_handler>(run)), rpc(keys::world_method::route));
        add(true,
            own(std::make_unique<privilege_gate<wh::world_geometry_request, wh::world_geometry_reply>>(
                std::make_unique<world_geometry_handler>(run, world_id),
                &wh::privileged_switches::world_geometry,
                run,
                journal)),
            rpc(keys::world_method::world_geometry));
        add(true,
            own(std::make_unique<privilege_gate<wh::ideal_objects_request, wh::ideal_objects_reply>>(
                std::make_unique<ideal_objects_handler>(run, journal),
                &wh::privileged_switches::ideal_objects,
                run,
                journal)),
            rpc(keys::world_method::ideal_objects));
        add(true, own(std::make_unique<capture_handler>(run, captures_, world_id)), rpc(keys::world_method::capture));
        add(true,
            own(std::make_unique<capture_payload_handler>(run, captures_)),
            [world_id](const std::string_view session) { return keys::all_capture_payloads(session, world_id); });

        add(false,
            own(std::make_unique<tile_handler>(packs_, *dependencies.cache)),
            [world_id](std::string_view) { return keys::all_world_tiles(world_id); });
        request_handler* const assets = own(std::make_unique<asset_handler>(packs_));
        add(false, assets, [world_id](std::string_view) { return keys::all_world_asset_tiles(world_id); });
        add(false, assets, [world_id](std::string_view) { return keys::all_world_asset_textures(world_id); });
    }

    request_handler* world_requests::find(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::find(handlers_, name, [](const auto& handler) { return handler->name(); });
        return found != handlers_.end() ? found->get() : nullptr;
    }

    // ---- Zenoh

    result<std::unique_ptr<request_server>> request_server::create(
        network::session& session,
        threading::thread_pool& pool,
        const world_requests& requests,
        const std::size_t threads,
        record_hashes* const hashes)
    {
        std::unique_ptr<request_server> server{ new request_server{ session, requests, hashes } };
        auto dispatcher = request_dispatcher::start(pool, threads);
        if (!dispatcher)
        {
            return std::unexpected{ std::move(dispatcher).error() };
        }
        server->dispatcher_ = std::move(*dispatcher);
        for (const request_endpoint& endpoint : requests.endpoints())
        {
            if (endpoint.session_scoped)
            {
                continue;
            }
            auto declared = server->declare(endpoint, {});
            if (!declared)
            {
                return std::unexpected{ std::move(declared).error() };
            }
            server->independent_.push_back(std::move(*declared));
        }
        return server;
    }

    request_server::~request_server()
    {
        unbind();
        independent_.clear();
        if (dispatcher_)
        {
            dispatcher_->stop();
        }
    }

    result<void> request_server::bind(const std::string_view session_id, std::string_view /*world_id*/)
    {
        unbind();
        for (const request_endpoint& endpoint : requests_.endpoints())
        {
            if (!endpoint.session_scoped)
            {
                continue;
            }
            auto declared = declare(endpoint, session_id);
            if (!declared)
            {
                unbind();
                return std::unexpected{ std::move(declared).error() };
            }
            bound_.push_back(std::move(*declared));
        }
        return {};
    }

    void request_server::unbind()
    {
        bound_.clear();
    }

    result<network::queryable>
        request_server::declare(const request_endpoint& endpoint, const std::string_view session_id)
    {
        auto key = endpoint.key(session_id);
        if (!key)
        {
            return std::unexpected{ std::move(key).error() };
        }
        return session_.declare_queryable(
            *key,
            [this, handler = endpoint.handler](network::incoming_query query) { answer(std::move(query), *handler); });
    }

    void request_server::answer(network::incoming_query query, request_handler& handler)
    {
        // The dispatcher copies what it's given of the query, which then goes with the completion
        auto shared = std::make_shared<network::incoming_query>(std::move(query));
        dispatcher_->submit(
            handler,
            { .key = shared->key(), .payload = shared->payload() },
            [this, shared, &handler](result<network::message_buffer> reply)
            {
                const auto log = log::get("world");
                if (!reply)
                {
                    log->warn("{} on {}: {}", handler.name(), shared->key(), reply.error().message);
                    (void)shared->reply_error(network::message_buffer{});
                    return;
                }
                if (hashes_ != nullptr)
                {
                    if (const auto prefix = handler.prefix({ .key = shared->key(), .payload = shared->payload() }))
                    {
                        hashes_->request_answered(*prefix, handler.name(), reply->span());
                    }
                }
                if (reply->size() >= shared_reply_size)
                {
                    if (auto buffer = session_.allocate_reply(reply->size()))
                    {
                        std::ranges::copy(reply->span(), buffer->data());
                        reply = std::move(*buffer);
                    }
                }
                if (auto sent = shared->reply(std::move(*reply)); !sent)
                {
                    log->debug("the reply on {} wasn't sent: {}", shared->key(), sent.error().message);
                }
            });
    }
} // namespace avis::world
