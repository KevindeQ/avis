#include "driver_host/world_connection.h"

#include "avis/threading/parallel_helpers.h"

namespace avis::driver_host
{
    result<network::message_buffer>
        world_connection::send(const network::keys::world_method method, network::message_buffer frame) const
    {
        auto key = network::keys::session_world_rpc(session_id_, world_id_, method);
        if (!key)
        {
            return std::unexpected{ std::move(key).error() };
        }
        return query(*key, std::move(frame));
    }

    result<network::message_buffer> world_connection::fetch(const std::string_view key) const
    {
        return query(key, network::message_buffer{});
    }

    result<network::message_buffer>
        world_connection::query(const std::string_view key, network::message_buffer payload) const
    {
        return threading::sync_wait_result(
            stdexec::write_env(
                session_->query(key, std::move(payload), backstop), stdexec::prop{ stdexec::get_stop_token, stop_ }));
    }
} // namespace avis::driver_host
