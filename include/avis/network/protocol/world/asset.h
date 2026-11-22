#ifndef AVIS_NETWORK_PROTOCOL_WORLD_ASSET_H
#define AVIS_NETWORK_PROTOCOL_WORLD_ASSET_H

// World assets for the Workbench's tile cache (docs/design/02-communication.md §5.10; docs/tasks/13-network.md
// §13.11). The request is the key itself (keys::world_asset_tile, keys::world_asset_texture); the reply is the stored
// file, a tile's glTF or one KTX2 texture, exactly as in the world asset pack.

#include "avis/network/protocol/message_type.h"

#include <cstddef>
#include <span>
#include <vector>

namespace avis::network::protocol::world
{
    // The payload is the file's bytes with no count or other field: the frame header's payload_size is its length.
    // So nothing can ever be appended to this message.
    struct asset_reply
    {
        static constexpr message_type type = message_type::asset_reply;

        std::vector<std::byte> contents;

        template<typename View>
        void serialize(View& view)
        {
            if constexpr (View::is_reader)
            {
                contents.resize(view.remaining());
                view.read_bytes(std::span{ contents });
            }
            else
            {
                view.write_bytes(std::as_bytes(std::span{ contents }));
            }
        }
    };
} // namespace avis::network::protocol::world

#endif
