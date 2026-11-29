#include "driver_host/driver_host_root.h"

#include "application/executable.h"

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
        namespace wh = network::protocol::world_host;

#ifndef AVIS_DRIVER_HOST_VERSION
#    define AVIS_DRIVER_HOST_VERSION "unknown"
#endif

        // Until the loading of a run exists (task 20.4): every load fails, so the service never asks for a phase
        class no_runs final : public run_executor
        {
        public:
            void load(run_binding, control::load_request, load_completion done) override
            {
                done(
                    { .status = control::load_status::load_failed,
                      .message = "this Driver Host can't load a run yet (task 20.4)" });
            }

            void advance(const wh::advance_request request, advance_completion done) override
            {
                done({ .step_index = request.step_index, .status = wh::phase_status::out_of_order });
            }

            void observe(const wh::observe_request request, observe_completion done) override
            {
                done({ .step_index = request.step_index, .status = wh::phase_status::out_of_order });
            }

            void replay(wh::host_phase, std::uint64_t, completion done) override
            {
                done();
            }

            void unload(completion done) override
            {
                done();
            }

            std::vector<std::string> set_layers(std::vector<std::string>) override
            {
                return {};
            }

            run_progress progress() const override
            {
                return {};
            }
        };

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
        root->executor_ = std::make_unique<no_runs>();

        host_description description{
            .host_id = configuration.host_id,
            .host_version = AVIS_DRIVER_HOST_VERSION,
            .host_name = application::computer_name(),
            .build_id = application::build_id(),
            .models = catalogue(options.models != nullptr ? *options.models : model::built_in_models()),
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
