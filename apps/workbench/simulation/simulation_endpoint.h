#ifndef AVIS_WORKBENCH_SIMULATION_SIMULATION_ENDPOINT_H
#define AVIS_WORKBENCH_SIMULATION_SIMULATION_ENDPOINT_H

// The World and the hosts as the Workbench's lockstep, run-file validation and panels see them (docs/design/
// 12-workbench.md §6.2): requests as senders, with no Zenoh in them. zenoh_endpoints.h implements them.
//
// An endpoint is one World, or one host in one slot of the scenario (its as_host_id, fixed while it's bound, A-98), in
// one Workbench session. Every request is a sender that sends nothing until it starts, completes on the IO context with
// the reply, and carries its request with it: the endpoint may go before the sender completes, the network session may
// not. A reply is whatever the process answered; its status is the caller's to look at. The errors are the network
// layer's (query_timeout, query_failed, no_reply, ...) and the framing's. Any thread may make the senders.

#include "avis/any_sender_of.h"
#include "avis/error.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/capture.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace avis::workbench::simulation
{
    namespace world_protocol = network::protocol::world;
    namespace host_protocol = network::protocol::host;

    class world_endpoint
    {
    public:
        virtual ~world_endpoint() = default;

        // The World's id, in its keys
        virtual const std::string& id() const noexcept = 0;

        // 02 §5.2, §5.4
        virtual any_sender_of<world_protocol::describe_reply> describe() = 0;
        virtual any_sender_of<world_protocol::connect_reply> connect() = 0;
        virtual any_sender_of<world_protocol::disconnect_reply>
            disconnect(std::chrono::milliseconds timeout = std::chrono::seconds{ 10 }) = 0;

        // 02 §5.5–§5.7
        virtual any_sender_of<world_protocol::load_reply> load(const world_protocol::load_request& request) = 0;
        virtual any_sender_of<world_protocol::step_result> step(const world_protocol::step_request& request) = 0;
        virtual any_sender_of<world_protocol::unload_reply> unload() = 0;

        // 02 §5.10: a tile's glTF
        virtual any_sender_of<world_protocol::asset_reply>
            asset(std::uint64_t tile_id, std::uint8_t lod, std::uint64_t hash) = 0;

        // 02a §9: a one-shot capture against the committed state, and a lidar payload from one of its reply's keys (the
        // sample, or the recorded frame). By default the World offers none.
        virtual any_sender_of<network::protocol::world_host::capture_reply>
            capture(const network::protocol::world_host::capture_request& /*request*/)
        {
            return stdexec::just_error(make_error(generic_error_kind::logic_error, "this World doesn't capture"));
        }
        virtual any_sender_of<network::protocol::world_host::lidar_points> capture_lidar(const std::string& /*key*/)
        {
            return stdexec::just_error(make_error(generic_error_kind::logic_error, "this World doesn't capture"));
        }

    protected:
        world_endpoint() = default;
        world_endpoint(const world_endpoint&) = default;
        world_endpoint& operator=(const world_endpoint&) = default;
    };

    class host_endpoint
    {
    public:
        virtual ~host_endpoint() = default;

        // The process's own id, for discovery, and the scenario's id it's connected as (A-96)
        virtual const std::string& id() const noexcept = 0;
        virtual const std::string& as_host_id() const noexcept = 0;

        // 02 §5.3, §5.4
        virtual any_sender_of<host_protocol::describe_reply> describe() = 0;
        virtual any_sender_of<host_protocol::connect_reply> connect() = 0;
        virtual any_sender_of<host_protocol::disconnect_reply>
            disconnect(std::chrono::milliseconds timeout = std::chrono::seconds{ 10 }) = 0;

        // 02 §5.8, §5.9
        virtual any_sender_of<host_protocol::load_reply> load(const host_protocol::load_request& request) = 0;
        virtual any_sender_of<host_protocol::unload_reply> unload() = 0;
        virtual any_sender_of<host_protocol::layers_reply> layers(const host_protocol::layers_request& request) = 0;

    protected:
        host_endpoint() = default;
        host_endpoint(const host_endpoint&) = default;
        host_endpoint& operator=(const host_endpoint&) = default;
    };
} // namespace avis::workbench::simulation

#endif
