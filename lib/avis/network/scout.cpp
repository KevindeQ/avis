#include "avis/network/scout.h"

#include "avis/io/io_context.h"
#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/posted_completion.h"
#include "avis/network/zenoh_configuration.h"
#include "avis/network/zenoh_glue.h"
#include "avis/network/zenoh_log.h"
#include "avis/runtime.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace avis::network
{
    std::string_view to_string(const node_kind kind) noexcept
    {
        switch (kind)
        {
        case node_kind::peer:
            return "peer";
        case node_kind::router:
            return "router";
        case node_kind::client:
            return "client";
        }
        return "unknown";
    }

    namespace detail
    {
        namespace
        {
            node_kind kind_of(const zenoh::WhatAmI whatami) noexcept
            {
                switch (whatami)
                {
                case Z_WHATAMI_ROUTER:
                    return node_kind::router;
                case Z_WHATAMI_CLIENT:
                    return node_kind::client;
                default:
                    return node_kind::peer;
                }
            }

            // A hello's locators, copied while the hello is alive. zenoh-cpp's Hello::get_locators returns views into
            // the array it has already dropped, so this reads them through zenoh-c directly.
            std::vector<std::string> locators_of(const zenoh::Hello& hello)
            {
                ::z_owned_string_array_t owned;
                ::z_hello_locators(zenoh::interop::as_loaned_c_ptr(hello), &owned);
                const ::z_loaned_string_array_t* const array = ::z_loan(owned);

                std::vector<std::string> locators;
                const std::size_t count = ::z_string_array_len(array);
                locators.reserve(count);
                for (std::size_t index = 0; index < count; ++index)
                {
                    const ::z_loaned_string_t* const text = ::z_string_array_get(array, index);
                    locators.emplace_back(::z_string_data(text), ::z_string_len(text));
                }
                ::z_drop(::z_move(owned));
                return locators;
            }
        } // namespace

        struct scout_core final : posted_completion<std::vector<scouted_node>>
        {
            scout_core(io::io_context& context, zenoh::Config config_in, const std::chrono::milliseconds timeout_in) :
                posted_completion{ context, "scout" },
                timeout{ timeout_in },
                config{ std::move(config_in) }
            {}

            const std::chrono::milliseconds timeout;
            std::optional<zenoh::Config> config; // taken by the scouting thread

            std::mutex nodes_mutex; // guards nodes
            std::vector<scouted_node> nodes;

            void on_hello(const zenoh::Hello& hello) noexcept
            {
                if (is_finished())
                {
                    return; // stopped: ignore the rest
                }
                try
                {
                    scouted_node node{ hello.get_id().to_string(), kind_of(hello.get_whatami()), locators_of(hello) };

                    const std::scoped_lock lock{ nodes_mutex };
                    const auto known = std::ranges::find(nodes, node.zenoh_id, &scouted_node::zenoh_id);
                    if (known == nodes.end())
                    {
                        nodes.push_back(std::move(node));
                        return;
                    }
                    for (std::string& locator : node.locators)
                    {
                        if (std::ranges::find(known->locators, locator) == known->locators.end())
                        {
                            known->locators.push_back(std::move(locator));
                        }
                    }
                }
                catch (const std::exception& failure)
                {
                    log::get("network")->warn("scout: a hello couldn't be read: {}", failure.what());
                }
            }

            // Zenoh's end of the scouting: every hello is in
            void on_drop() noexcept
            {
                try
                {
                    std::vector<scouted_node> found;
                    {
                        const std::scoped_lock lock{ nodes_mutex };
                        found = std::move(nodes);
                    }
                    std::ranges::sort(found, {}, &scouted_node::zenoh_id);
                    finish(std::move(found));
                }
                catch (...)
                {
                    finish(std::unexpected{ avis::make_error(std::current_exception()) });
                }
            }

            // On the scouting thread: blocks for the timeout
            void run() noexcept
            {
                try
                {
                    zenoh::ScoutOptions options = zenoh::ScoutOptions::create_default();
                    options.timeout_ms = static_cast<std::size_t>(timeout.count());
                    options.what = zenoh::What::Z_WHAT_ROUTER_PEER_CLIENT;

                    const std::shared_ptr<scout_core> self = std::static_pointer_cast<scout_core>(shared_from_this());
                    zenoh::Config taken = std::move(*config);
                    config.reset();

                    const zenoh_error_capture capture;
                    zenoh::ZResult status = Z_OK;
                    zenoh::scout(
                        std::move(taken),
                        [self](const zenoh::Hello& hello) { self->on_hello(hello); },
                        [self] { self->on_drop(); },
                        std::move(options),
                        &status);
                    if (status != Z_OK)
                    {
                        finish(
                            std::unexpected{ make_error(
                                network_error_kind::invalid_configuration,
                                capture.describe("Zenoh couldn't scout with the configuration")) });
                    }
                }
                catch (...)
                {
                    finish(std::unexpected{ avis::make_error(std::current_exception()) });
                }
            }
        };

        scout_operation::scout_operation() noexcept = default;
        scout_operation::~scout_operation() = default;

        bool scout_operation::prepare(
            const session_configuration& configuration,
            io::io_context& context,
            const std::chrono::milliseconds timeout) noexcept
        {
            try
            {
                install_zenoh_logging();
                auto config = make_zenoh_config(configuration);
                if (!config)
                {
                    complete(std::unexpected{ std::move(config).error() });
                    return false;
                }

                core_ = std::make_shared<scout_core>(context, *std::move(config), timeout);
                if (!core_->attach(*this))
                {
                    core_.reset();
                    complete_stopped(); // the context is stopping
                    return false;
                }
                return true;
            }
            catch (...)
            {
                if (core_)
                {
                    core_->detach();
                    core_.reset();
                }
                complete(std::unexpected{ avis::make_error(std::current_exception()) });
                return false;
            }
        }

        void scout_operation::submit() noexcept
        {
            // Once submitted, the operation can complete (and be destroyed) at any time: only locals from here on
            const std::shared_ptr<scout_core> core = core_;
            if (core->begin())
            {
                return; // stopped before it began
            }
            try
            {
                std::thread{ [core] { core->run(); } }.detach();
            }
            catch (const std::system_error& failure)
            {
                core->finish(
                    std::unexpected{ avis::make_error(
                        generic_error_kind::unhandled_exception,
                        std::format("scout: the scouting thread couldn't start: {}", failure.what())) });
            }
        }

        void scout_operation::request_cancel() noexcept
        {
            // The stop callback runs while the operation is alive: its reset() in complete() waits for it
            core_->request_stop();
        }
    } // namespace detail

    scout_sender
        scout(const session_configuration& configuration, const std::optional<std::chrono::milliseconds> timeout)
    {
        return scout(runtime::io_context(), configuration, timeout);
    }

    scout_sender scout(
        io::io_context& context,
        const session_configuration& configuration,
        const std::optional<std::chrono::milliseconds> timeout)
    {
        return scout_sender{ configuration, context, timeout.value_or(configuration.scouting.timeout) };
    }
} // namespace avis::network
