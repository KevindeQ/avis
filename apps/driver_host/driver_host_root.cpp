#include "driver_host/driver_host_root.h"

#include "application/executable.h"
#include "driver_host/belief_publisher.h"
#include "driver_host/step_executor.h"
#include "driver_host/tile_payload_cache.h"
#include "driver_host/watchdog.h"

#include "avis/runtime.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace avis::driver_host
{
    namespace
    {
        namespace control = network::protocol::host;

#ifndef AVIS_DRIVER_HOST_VERSION
#    define AVIS_DRIVER_HOST_VERSION "unknown"
#endif

        std::vector<control::model_info> catalogue(const model::model_registry& registry)
        {
            std::vector<control::model_info> models;
            for (const model::model_info* const info : registry.all())
            {
                models.push_back(
                    { .name = std::string{ info->name },
                      .version = std::string{ info->version },
                      .description = std::string{ info->description },
                      .parameters_schema = std::string{ info->parameters_schema } });
            }
            return models;
        }
    } // namespace

    driver_host_root::driver_host_root() = default;

    result<std::unique_ptr<driver_host_root>> driver_host_root::create(
        const driver_host_configuration& configuration, const driver_host_root_options& options)
    {
        std::unique_ptr<driver_host_root> root{ new driver_host_root };

        // Zenoh, with scouting replies and autoconnect [] (02 §2)
        auto session = network::session::open(options.zenoh.value_or(effective_session_configuration(configuration)));
        if (!session)
        {
            return std::unexpected{ std::move(session).error() };
        }
        root->session_.emplace(std::move(*session));

        const model::model_registry& models = options.models != nullptr ? *options.models : model::built_in_models();
        root->tiles_ =
            std::make_unique<tile_payload_cache>(configuration.tile_cache.path, configuration.tile_cache.size_limit);
        root->output_ = std::make_unique<belief_publisher>();
        auto calls = watchdog::start(runtime::thread_pool(), configuration, options.dump_directory);
        if (!calls)
        {
            return std::unexpected{ std::move(calls).error() };
        }
        root->watchdog_ = std::move(*calls);
        auto executor = step_executor::start(
            *root->session_,
            runtime::thread_pool(),
            { .models = &models,
              .output = { .belief = root->output_.get(),
                          .debug = root->output_.get(),
                          .signals = root->output_.get(),
                          .events = root->output_.get(),
                          .steps = root->output_.get() },
              .tiles = root->tiles_.get(),
              .calls = root->watchdog_.get(),
              .suggested_thread_count = static_cast<unsigned>(runtime::configuration().parallel.workers) });
        if (!executor)
        {
            return std::unexpected{ std::move(executor).error() };
        }
        root->executor_ = std::move(*executor);

        host_description description{
            .host_id = configuration.host_id,
            .host_version = AVIS_DRIVER_HOST_VERSION,
            .host_name = application::computer_name(),
            .build_id = application::build_id(),
            .models = catalogue(models),
            .debug_mode = { .enabled = configuration.debug.enabled,
                            .lease_ms = configuration.debug.enabled ?
                                            static_cast<std::uint32_t>(configuration.debug.zenoh_lease.count()) :
                                            0 },
        };
        auto service =
            host_service::start(*root->session_, *root->executor_, runtime::thread_pool(), std::move(description));
        if (!service)
        {
            return std::unexpected{ std::move(service).error() };
        }
        root->service_ = std::move(*service);
        return root;
    }

    driver_host_root::~driver_host_root()
    {
        service_.reset();
        executor_.reset();
        if (session_)
        {
            session_->close();
        }
    }
} // namespace avis::driver_host
