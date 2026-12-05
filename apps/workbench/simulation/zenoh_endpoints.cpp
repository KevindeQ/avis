#include "simulation/zenoh_endpoints.h"

#include "avis/io/asio_use_sender.h"
#include "avis/io/io_context.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/runtime.h"
#include "avis/threading/parallel_helpers.h"

#include <asio/steady_timer.hpp>
#include <stdexec/execution.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace keys = network::keys;
        using std::chrono::milliseconds;
        using std::chrono::steady_clock;

        any_sender_of<> delay(const milliseconds duration)
        {
            return stdexec::just(std::make_unique<asio::steady_timer>(runtime::io_context().native())) |
                   stdexec::let_value(
                       [duration](std::unique_ptr<asio::steady_timer>& timer)
                       {
                           timer->expires_after(duration);
                           return timer->async_wait(io::use_sender);
                       }) |
                   threading::into_internal_error();
        }

        // A request as it's sent, and again on no_reply until `retry_until`
        struct outgoing_request
        {
            const network::session* session = nullptr;
            std::string key;
            network::message_buffer frame;
            milliseconds timeout{};
            milliseconds retry_interval{};
            milliseconds retry_for{}; // 0: never sent again
        };

        any_sender_of<network::message_buffer>
            send(std::shared_ptr<const outgoing_request> request, const steady_clock::time_point retry_until)
        {
            auto attempt = request->session->query(request->key, request->frame.clone(), request->timeout);
            return std::move(attempt) |
                   stdexec::let_error(
                       [request, retry_until](const error& failure) -> any_sender_of<network::message_buffer>
                       {
                           if (!network::is_error(failure, network::network_error_kind::no_reply) ||
                               steady_clock::now() + request->retry_interval >= retry_until)
                           {
                               return stdexec::just_error(failure);
                           }
                           return delay(request->retry_interval) |
                                  stdexec::let_value([request, retry_until] { return send(request, retry_until); }) |
                                  threading::into_internal_error();
                       }) |
                   threading::into_internal_error();
        }

        template<typename Reply>
        any_sender_of<Reply> decode(const std::span<const std::byte> frame)
        {
            auto decoded = network::decode_message<Reply>(frame);
            if (!decoded)
            {
                return stdexec::just_error(std::move(decoded).error());
            }
            return stdexec::just(std::move(decoded->second));
        }

        // The reply to a request whose key and frame may have failed
        template<typename Reply>
        any_sender_of<Reply> call(result<outgoing_request> made)
        {
            if (!made)
            {
                return stdexec::just_error(std::move(made).error());
            }
            auto request = std::make_shared<const outgoing_request>(std::move(*made));
            // The retries' time counts from the start, not from here
            return stdexec::just(std::move(request)) |
                   stdexec::let_value([](const std::shared_ptr<const outgoing_request>& request)
                                      { return send(request, steady_clock::now() + request->retry_for); }) |
                   stdexec::let_value([](const network::message_buffer& reply)
                                      { return decode<Reply>(reply.span()); }) |
                   threading::into_internal_error();
        }

        // What both endpoints are made of
        class endpoint_base
        {
        protected:
            endpoint_base(const network::session& session, endpoint_options options) :
                session_{ &session },
                options_{ std::move(options) }
            {}

            template<typename Request>
            result<outgoing_request> request(
                result<std::string> key,
                const Request& message,
                const milliseconds timeout,
                const bool retried = true,
                const std::uint64_t sequence = 0) const
            {
                if (!key)
                {
                    return std::unexpected{ std::move(key).error() };
                }
                auto frame = network::encode_message(sequence, message);
                if (!frame)
                {
                    return std::unexpected{ std::move(frame).error() };
                }
                return outgoing_request{ .session = session_,
                                         .key = std::move(*key),
                                         .frame = std::move(*frame),
                                         .timeout = timeout,
                                         .retry_interval = options_.retry_interval,
                                         .retry_for =
                                             retried ? std::min(options_.retry_for, timeout) : milliseconds{ 0 } };
            }

            const network::session* session_;
            endpoint_options options_;
        };

        class zenoh_world_endpoint final : public world_endpoint, private endpoint_base
        {
        public:
            zenoh_world_endpoint(const network::session& session, endpoint_options options, std::string world_id) :
                endpoint_base{ session, std::move(options) },
                world_id_{ std::move(world_id) }
            {}

            const std::string& id() const noexcept override
            {
                return world_id_;
            }

            any_sender_of<world_protocol::describe_reply> describe() override
            {
                return call<world_protocol::describe_reply>(request(
                    keys::world_rpc(world_id_, keys::discovery_method::describe),
                    world_protocol::describe_request{ .protocol_major = network::workbench_world_protocol.major,
                                                      .protocol_minor = network::workbench_world_protocol.minor },
                    options_.control_timeout));
            }

            any_sender_of<world_protocol::connect_reply> connect() override
            {
                return call<world_protocol::connect_reply>(request(
                    keys::world_rpc(world_id_, keys::discovery_method::connect),
                    world_protocol::connect_request{ .protocol_major = network::workbench_world_protocol.major,
                                                     .protocol_minor = network::workbench_world_protocol.minor,
                                                     .workbench_version = options_.workbench_version,
                                                     .session_id = options_.session_id,
                                                     .as_host_id = {} },
                    options_.control_timeout));
            }

            any_sender_of<world_protocol::disconnect_reply> disconnect(const milliseconds timeout) override
            {
                return call<world_protocol::disconnect_reply>(
                    request(key(keys::world_method::disconnect), world_protocol::disconnect_request{}, timeout));
            }

            any_sender_of<world_protocol::load_reply> load(const world_protocol::load_request& message) override
            {
                return call<world_protocol::load_reply>(
                    request(key(keys::world_method::load), message, options_.load_timeout));
            }

            any_sender_of<world_protocol::step_result> step(const world_protocol::step_request& message) override
            {
                return call<world_protocol::step_result>(
                    request(key(keys::world_method::step), message, options_.step_timeout, false, message.step_index));
            }

            any_sender_of<world_protocol::unload_reply> unload() override
            {
                return call<world_protocol::unload_reply>(request(
                    key(keys::world_method::unload), world_protocol::unload_request{}, options_.control_timeout));
            }

            // The key is the whole request (02 §5.10)
            any_sender_of<world_protocol::asset_reply>
                asset(const std::uint64_t tile_id, const std::uint8_t lod, const std::uint64_t hash) override
            {
                auto asset_key = keys::world_asset_tile(world_id_, tile_id, lod, hash);
                if (!asset_key)
                {
                    return stdexec::just_error(std::move(asset_key).error());
                }
                return call<world_protocol::asset_reply>(outgoing_request{ .session = session_,
                                                                           .key = std::move(*asset_key),
                                                                           .frame = {},
                                                                           .timeout = options_.asset_timeout,
                                                                           .retry_interval = options_.retry_interval,
                                                                           .retry_for = milliseconds{ 0 } });
            }

            any_sender_of<network::protocol::world_host::capture_reply>
                capture(const network::protocol::world_host::capture_request& message) override
            {
                return call<network::protocol::world_host::capture_reply>(
                    request(key(keys::world_method::capture), message, options_.control_timeout));
            }

            // The key is the whole request, the payload the bulk reply (02a §9)
            any_sender_of<network::protocol::world_host::lidar_points>
                capture_lidar(const std::string& payload_key) override
            {
                return call<network::protocol::world_host::lidar_points>(
                    outgoing_request{ .session = session_,
                                      .key = payload_key,
                                      .frame = {},
                                      .timeout = options_.asset_timeout,
                                      .retry_interval = options_.retry_interval,
                                      .retry_for = milliseconds{ 0 } });
            }

        private:
            result<std::string> key(const keys::world_method method) const
            {
                return keys::session_world_rpc(options_.session_id, world_id_, method);
            }

            std::string world_id_;
        };

        class zenoh_host_endpoint final : public host_endpoint, private endpoint_base
        {
        public:
            zenoh_host_endpoint(
                const network::session& session,
                endpoint_options options,
                std::string host_id,
                std::string as_host_id) :
                endpoint_base{ session, std::move(options) },
                host_id_{ std::move(host_id) },
                as_host_id_{ std::move(as_host_id) }
            {}

            const std::string& id() const noexcept override
            {
                return host_id_;
            }

            const std::string& as_host_id() const noexcept override
            {
                return as_host_id_;
            }

            any_sender_of<host_protocol::describe_reply> describe() override
            {
                return call<host_protocol::describe_reply>(request(
                    keys::host_rpc(host_id_, keys::discovery_method::describe),
                    host_protocol::describe_request{ .protocol_major = network::workbench_host_protocol.major,
                                                     .protocol_minor = network::workbench_host_protocol.minor },
                    options_.control_timeout));
            }

            any_sender_of<host_protocol::connect_reply> connect() override
            {
                return call<host_protocol::connect_reply>(request(
                    keys::host_rpc(host_id_, keys::discovery_method::connect),
                    host_protocol::connect_request{ .protocol_major = network::workbench_host_protocol.major,
                                                    .protocol_minor = network::workbench_host_protocol.minor,
                                                    .workbench_version = options_.workbench_version,
                                                    .session_id = options_.session_id,
                                                    .as_host_id = as_host_id_ },
                    options_.control_timeout));
            }

            any_sender_of<host_protocol::disconnect_reply> disconnect(const milliseconds timeout) override
            {
                return call<host_protocol::disconnect_reply>(
                    request(key(keys::host_method::disconnect), host_protocol::disconnect_request{}, timeout));
            }

            any_sender_of<host_protocol::load_reply> load(const host_protocol::load_request& message) override
            {
                return call<host_protocol::load_reply>(
                    request(key(keys::host_method::load), message, options_.load_timeout));
            }

            any_sender_of<host_protocol::unload_reply> unload() override
            {
                return call<host_protocol::unload_reply>(
                    request(key(keys::host_method::unload), host_protocol::unload_request{}, options_.control_timeout));
            }

            any_sender_of<host_protocol::layers_reply> layers(const host_protocol::layers_request& message) override
            {
                return call<host_protocol::layers_reply>(
                    request(key(keys::host_method::layers), message, options_.control_timeout));
            }

        private:
            result<std::string> key(const keys::host_method method) const
            {
                return keys::session_host_rpc(options_.session_id, as_host_id_, method);
            }

            std::string host_id_;
            std::string as_host_id_;
        };
    } // namespace

    result<std::unique_ptr<world_endpoint>>
        make_world_endpoint(const network::session& session, endpoint_options options, std::string world_id)
    {
        if (auto key = keys::session_world_rpc(options.session_id, world_id, keys::world_method::load); !key)
        {
            return std::unexpected{ std::move(key).error() };
        }
        return std::make_unique<zenoh_world_endpoint>(session, std::move(options), std::move(world_id));
    }

    result<std::unique_ptr<host_endpoint>> make_host_endpoint(
        const network::session& session, endpoint_options options, std::string host_id, std::string as_host_id)
    {
        if (auto key = keys::host_rpc(host_id, keys::discovery_method::connect); !key)
        {
            return std::unexpected{ std::move(key).error() };
        }
        if (auto key = keys::session_host_rpc(options.session_id, as_host_id, keys::host_method::load); !key)
        {
            return std::unexpected{ std::move(key).error() };
        }
        return std::make_unique<zenoh_host_endpoint>(
            session, std::move(options), std::move(host_id), std::move(as_host_id));
    }
} // namespace avis::workbench::simulation
