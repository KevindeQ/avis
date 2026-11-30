#ifndef AVIS_WORLD_REQUESTS_REQUEST_SERVER_H
#define AVIS_WORLD_REQUESTS_REQUEST_SERVER_H

// The World's requests over Zenoh (docs/design/02a-world-host-protocol.md §2, 02 §5.10): request_endpoints are the
// handlers with their keys, request_server declares a queryable for each and answers on the request threads. tile and
// asset are there as long as the World, the others while it's bound to a session (05 §12). Bulk replies go through
// shared memory when the session has it.
//
// Threads: create, bind, unbind and the destructor on one thread at a time, never a request thread's or a Zenoh
// handler's; the Zenoh threads only submit.

#include "world/geometry/ground_rule.h"
#include "world/record_hashes.h"
#include "world/requests/capture_requests.h"
#include "world/requests/request_dispatcher.h"
#include "world/requests/request_handler.h"
#include "world/requests/request_journal.h"
#include "world/requests/run_access.h"
#include "world/requests/tile_requests.h"
#include "world/tile_source.h"
#include "world/world_catalogue.h"
#include "world/world_service.h"

#include "avis/error.h"
#include "avis/network/queryable.h"
#include "avis/network/session.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/threading/thread_pool.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    struct request_endpoint
    {
        bool session_scoped = true; // otherwise its key doesn't depend on the session
        std::function<result<std::string>(std::string_view session_id)> key;
        request_handler* handler = nullptr;
    };

    // What the built-in handlers take; everything outlives them
    struct request_dependencies
    {
        std::string world_id; // the World's, in the keys
        run_access* run = nullptr;
        request_journal* journal = nullptr;
        tile_source* tiles = nullptr;
        scene::asset_cache* cache = nullptr;
        std::vector<world_location> worlds;
        geometry::ground_rule_settings ground;
    };

    // Every request of 02a §6, §7 and §9 and 02 §5.10, the privileged ones behind their gate
    class world_requests
    {
    public:
        explicit world_requests(const request_dependencies& dependencies);

        const std::vector<request_endpoint>& endpoints() const noexcept
        {
            return endpoints_;
        }

        // By its name; nullptr for none
        request_handler* find(std::string_view name) const noexcept;

    private:
        void add(
            bool session_scoped, request_handler* handler, std::function<result<std::string>(std::string_view)> key);
        template<typename Handler>
        Handler* own(std::unique_ptr<Handler> handler);

        offered_packs packs_;
        capture_store captures_;
        std::vector<std::unique_ptr<request_handler>> handlers_;
        std::vector<request_endpoint> endpoints_;
    };

    // What describe advertises (02 §5.2)
    std::vector<std::string> world_service_names();
    std::vector<std::string> privileged_request_names();

    class request_server final : public session_endpoints
    {
    public:
        // Starts the request threads and declares the session-independent endpoints. `hashes`, if any, gets the
        // replies to the hosts' requests, before they're sent. Fails with the pool's and the session's errors.
        static result<std::unique_ptr<request_server>> create(
            network::session& session,
            threading::thread_pool& pool,
            const world_requests& requests,
            std::size_t threads = 2,
            record_hashes* hashes = nullptr);

        // Undeclares everything, then stops the request threads
        ~request_server() override;

        request_server(const request_server&) = delete;
        request_server& operator=(const request_server&) = delete;

        result<void> bind(std::string_view session_id, std::string_view world_id) override;
        void unbind() override;

    private:
        request_server(network::session& session, const world_requests& requests, record_hashes* const hashes) noexcept
            :
            session_{ session },
            requests_{ requests },
            hashes_{ hashes }
        {}

        result<network::queryable> declare(const request_endpoint& endpoint, std::string_view session_id);
        void answer(network::incoming_query query, request_handler& handler);

        network::session& session_;
        const world_requests& requests_;
        record_hashes* hashes_;
        std::unique_ptr<request_dispatcher> dispatcher_;
        std::vector<network::queryable> independent_;
        std::vector<network::queryable> bound_;
    };
} // namespace avis::world

#endif
