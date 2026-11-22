#ifndef AVIS_TESTS_HELPERS_FAKE_SUPPORT_H
#define AVIS_TESTS_HELPERS_FAKE_SUPPORT_H

// What the fake World and the fake host share (docs/tasks/13-network.md §13.13): a service thread, a heartbeat
// thread, scripted stream messages, framing that throws, and a query that can be waited on with an inactivity rule.
// Test helpers only: they use the network layer and the protocol types, nothing of the World or the Driver Host.

#include "avis/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/network/queryable.h"
#include "avis/network/session.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace avis::tests
{
    // A failure inside a fake: thrown, caught by the handler wrappers and logged
    class fake_error : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    // The value of a key builder; throws on an invalid part
    std::string checked_key(result<std::string> key);

    // message framed with sequence; throws when it can't be encoded
    template<network::framed_message T>
    network::message_buffer encode_frame(const std::uint64_t sequence, const T& message)
    {
        auto encoded = network::encode_message(sequence, message);
        if (!encoded)
        {
            throw fake_error{ encoded.error().message };
        }
        return std::move(*encoded);
    }

    // The message of a frame of type T, or nullopt when it doesn't decode
    template<network::framed_message T>
    std::optional<T> decode_frame(const std::span<const std::byte> frame)
    {
        auto decoded = network::decode_message<T>(frame);
        if (!decoded)
        {
            return std::nullopt;
        }
        return std::move(decoded->second);
    }

    // Answers query with message framed with sequence; a failed reply (the querier gone) is ignored
    template<network::framed_message T>
    void reply_with(network::incoming_query& query, const T& message, const std::uint64_t sequence = 0)
    {
        (void)query.reply(encode_frame(sequence, message));
    }

    // ---- Declarations that throw when the session refuses them

    // Scene streams and samples are reliable and block (02 §3); heartbeats are best effort and drop
    inline constexpr network::publisher_options stream_publisher_options{ .reliability = network::reliability::reliable,
                                                                          .congestion =
                                                                              network::congestion_control::block };
    inline constexpr network::publisher_options status_publisher_options{
        .reliability = network::reliability::best_effort, .congestion = network::congestion_control::drop
    };

    network::publisher
        make_publisher(network::session& session, const std::string& key, network::publisher_options options);
    network::liveliness_token make_liveliness(network::session& session, const std::string& key);
    network::subscriber
        make_subscriber(network::session& session, const std::string& key, network::message_handler handler);
    network::liveliness_watch
        make_liveliness_watch(network::session& session, const std::string& key, network::liveliness_handler handler);

    class serial_queue;

    // A queryable whose queries are handled on queue, so the Zenoh thread only posts
    network::queryable make_posted_queryable(
        network::session& session,
        serial_queue& queue,
        const std::string& key,
        std::function<void(network::incoming_query)> handle);

    // ---- Time

    std::int64_t steady_now_ns();
    std::uint32_t milliseconds_since(std::chrono::steady_clock::time_point start);
    std::uint64_t microseconds_since(std::chrono::steady_clock::time_point start);

    // A scene stream message of a script: framed with the source's stream sequence when it's published
    template<typename Channel>
    struct stream_message
    {
        Channel channel{};
        std::function<network::message_buffer(std::uint64_t sequence)> encode;
    };

    template<typename Channel, network::framed_message T>
    stream_message<Channel> make_stream_message(const Channel channel, T message)
    {
        return { channel,
                 [message = std::move(message)](const std::uint64_t sequence)
                 { return encode_frame(sequence, message); } };
    }

    using world_stream_message = stream_message<network::keys::world_scene_channel>;
    using host_stream_message = stream_message<network::keys::host_scene_channel>;

    // One thread that runs posted work in order. The fakes keep their state on it, so the Zenoh handlers only post.
    // Exceptions from work are logged and dropped.
    class serial_queue
    {
    public:
        explicit serial_queue(std::string name);
        ~serial_queue();

        serial_queue(const serial_queue&) = delete;
        serial_queue& operator=(const serial_queue&) = delete;

        void post(std::move_only_function<void()> work);

        // Runs work on the queue and waits for it (never from the queue's own thread)
        void run(std::move_only_function<void()> work);

        // Stops taking work, drops what is queued and joins the thread
        void stop();

    private:
        void loop();

        std::string name_;
        std::mutex mutex_;
        std::condition_variable wake_;
        std::deque<std::move_only_function<void()>> work_;
        bool stopping_ = false;
        std::thread thread_;
    };

    // Calls beat every interval while active (02 §5.11, 02a §3.4: every 500 ms while a load or a step is in progress,
    // and once when it ends). silence() suppresses the beats without ending the activity: a scripted silent phase.
    class heartbeat
    {
    public:
        heartbeat(std::chrono::milliseconds interval, std::function<void()> beat);
        ~heartbeat();

        heartbeat(const heartbeat&) = delete;
        heartbeat& operator=(const heartbeat&) = delete;

        // Beats at once, then every interval
        void start();
        // Stops beating, waits for a beat in progress, then beats once more (the end of the activity)
        void stop();
        void silence(bool silent);

    private:
        void loop();

        std::chrono::milliseconds interval_;
        std::function<void()> beat_;
        std::mutex mutex_; // held while beating, so stop() returns with no beat running
        std::condition_variable wake_;
        bool active_ = false;
        bool silent_ = false;
        bool stopping_ = false;
        std::uint64_t generation_ = 0;
        std::thread thread_;
    };

    // A query that runs in the background and can be waited on in slices, so the waiter can apply an inactivity rule
    // (02 §7.2 rule 5) instead of the query's own timeout, which is only the backstop
    class pending_reply
    {
    public:
        static std::shared_ptr<pending_reply> start(
            const network::session& session,
            const std::string& key,
            network::message_buffer payload,
            std::chrono::milliseconds backstop);

        // Waits at most timeout; true when the query has completed
        bool wait_for(std::chrono::milliseconds timeout);
        bool done();

        // The completion, once done()
        result<network::message_buffer> take();

        // Called by the completion
        void finish(result<network::message_buffer> outcome);

    private:
        std::mutex mutex_;
        std::condition_variable completed_;
        std::optional<result<network::message_buffer>> outcome_;
    };

    // Sends request on key and waits for its reply of type Reply, up to timeout; throws on any failure
    template<network::framed_message Reply, network::framed_message Request>
    Reply call(
        const network::session& session,
        const std::string& key,
        const Request& request,
        const std::chrono::milliseconds timeout,
        const std::uint64_t sequence = 0)
    {
        auto pending = pending_reply::start(session, key, encode_frame(sequence, request), timeout);
        pending->wait_for(timeout + std::chrono::seconds{ 5 });
        if (!pending->done())
        {
            throw fake_error{ "a query on '" + key + "' didn't complete" };
        }
        auto reply = pending->take();
        if (!reply)
        {
            throw fake_error{ "the query on '" + key + "' failed: " + reply.error().message };
        }
        auto decoded = decode_frame<Reply>(reply->span());
        if (!decoded)
        {
            throw fake_error{ "the reply on '" + key + "' doesn't decode" };
        }
        return std::move(*decoded);
    }
} // namespace avis::tests

#endif
