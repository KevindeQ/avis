#ifndef AVIS_SHARED_APPLICATION_SERVICE_SUPPORT_H
#define AVIS_SHARED_APPLICATION_SERVICE_SUPPORT_H

// What the World's and the Driver Host's services share (docs/design/02-communication.md §4, §5): decoding requests,
// answering queries, and the way back from an executor's completion to the service thread.

#include "application/work_queue.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/message_buffer.h"
#include "avis/network/queryable.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

namespace avis::application
{
    template<typename T>
    std::optional<T> decode_request(const std::span<const std::byte> frame)
    {
        auto decoded = network::decode_message<T>(frame);
        if (!decoded)
        {
            return std::nullopt;
        }
        return std::move(decoded->second);
    }

    // Answers `query` with `message`; a failed reply (the querier gone) is logged, not an error of the application
    template<typename T>
    void answer(spdlog::logger& log, network::incoming_query& query, const T& message, const std::uint64_t sequence = 0)
    {
        auto frame = network::encode_message(sequence, message);
        if (!frame)
        {
            log.error("couldn't encode the reply on {}: {}", query.key(), frame.error().message);
            (void)query.reply_error(network::message_buffer{});
            return;
        }
        if (auto replied = query.reply(std::move(*frame)); !replied)
        {
            log.debug("the reply on {} wasn't sent: {}", query.key(), replied.error().message);
        }
    }

    // Where an executor's completions go: the service thread while the service lives, nowhere after. Shared by the
    // service and the completions, which may outlive it.
    struct completion_gate
    {
        std::mutex mutex;
        work_queue* queue = nullptr;

        void post(work_queue::work item)
        {
            const std::scoped_lock lock{ mutex };
            if (queue != nullptr)
            {
                queue->post(std::move(item));
            }
        }
    };
} // namespace avis::application

#endif
