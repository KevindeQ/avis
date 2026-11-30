#ifndef AVIS_DRIVER_HOST_DRIVER_HOST_ROOT_H
#define AVIS_DRIVER_HOST_DRIVER_HOST_ROOT_H

// The Driver Host's composition root (docs/design/05a-driver-host.md §10, docs/tasks/20-driver-host.md): the only place
// that knows the concrete types. It opens the Zenoh session and creates the watchdog, the executor
// and the service.
//
// Thread: created and destroyed on the main thread, with avis::runtime alive.

#include "driver_host/driver_host_configuration.h"
#include "driver_host/host_service.h"
#include "driver_host/model/registry.h"
#include "driver_host/run_executor.h"

#include "avis/error.h"
#include "avis/network/session.h"

#include <filesystem>
#include <memory>
#include <optional>

namespace avis::driver_host
{
    class belief_publisher;
    class tile_payload_cache;
    class watchdog;

    struct driver_host_root_options
    {
        std::filesystem::path dump_directory = "logs"; // the watchdog's minidumps

        // Tests: the Zenoh session's configuration instead of effective_session_configuration (loopback endpoints, no
        // multicast), and the models instead of the built-in ones
        std::optional<network::session_configuration> zenoh;
        const model::model_registry* models = nullptr;
    };

    class driver_host_root
    {
    public:
        // Opens the Zenoh session, then starts the service, which makes the host discoverable. Fails, ending the
        // process, when the session can't open or a thread or the service can't start.
        static result<std::unique_ptr<driver_host_root>>
            create(const driver_host_configuration& configuration, const driver_host_root_options& options = {});

        // The service first (the host disappears), then the executor with its run; the session closes last
        ~driver_host_root();

        driver_host_root(const driver_host_root&) = delete;
        driver_host_root& operator=(const driver_host_root&) = delete;

        host_service& service() noexcept
        {
            return *service_;
        }

        network::session& session() noexcept
        {
            return *session_;
        }

    private:
        driver_host_root();

        std::optional<network::session> session_;
        std::unique_ptr<tile_payload_cache> tiles_;
        std::unique_ptr<belief_publisher> output_;
        std::unique_ptr<watchdog> watchdog_; // nullptr in debug mode
        std::unique_ptr<run_executor> executor_;
        std::unique_ptr<host_service> service_;
    };
} // namespace avis::driver_host

#endif
