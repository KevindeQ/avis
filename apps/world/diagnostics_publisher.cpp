#include "world/diagnostics_publisher.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"

#include <spdlog/sinks/base_sink.h>

#include <deque>
#include <format>
#include <mutex>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace keys = network::keys;

        constexpr network::publisher_options best_effort{ .reliability = network::reliability::best_effort,
                                                          .congestion = network::congestion_control::drop };

        // Set on the publisher's thread: what it logs isn't published
        thread_local bool publishing_thread = false;

        protocol::log_level to_protocol(const spdlog::level::level_enum level) noexcept
        {
            switch (level)
            {
            case spdlog::level::trace:
                return protocol::log_level::trace;
            case spdlog::level::debug:
                return protocol::log_level::debug;
            case spdlog::level::warn:
                return protocol::log_level::warn;
            case spdlog::level::err:
                return protocol::log_level::error;
            case spdlog::level::critical:
                return protocol::log_level::critical;
            default:
                return protocol::log_level::info;
            }
        }

        std::int64_t nanoseconds(const std::chrono::system_clock::time_point time) noexcept
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
        }
    } // namespace

    class diagnostics_publisher::log_sink final : public spdlog::sinks::base_sink<std::mutex>
    {
    public:
        log_sink(const std::size_t capacity, const std::atomic<std::uint64_t>& step) :
            capacity_{ capacity },
            step_{ &step }
        {
            set_level(spdlog::level::info);
        }

        // What's called, under the sink's lock, when the first record after a take arrives; null: records are dropped
        void open(std::function<void()> wake)
        {
            const std::scoped_lock lock{ mutex_ };
            wake_ = std::move(wake);
            pending_.clear();
            dropped_ = 0;
        }

        std::pair<std::deque<protocol::log_record>, std::size_t> take()
        {
            const std::scoped_lock lock{ mutex_ };
            return { std::exchange(pending_, {}), std::exchange(dropped_, 0) };
        }

    protected:
        void sink_it_(const spdlog::details::log_msg& message) override
        {
            if (!wake_ || publishing_thread)
            {
                return;
            }
            if (pending_.size() >= capacity_)
            {
                ++dropped_;
                return;
            }
            pending_.push_back(
                { .timestamp_ns = nanoseconds(message.time),
                  .level = to_protocol(message.level),
                  .logger = std::string{ message.logger_name.data(), message.logger_name.size() },
                  .message = std::string{ message.payload.data(), message.payload.size() },
                  .step_index = step_->load() });
            if (pending_.size() == 1)
            {
                wake_();
            }
        }

        void flush_() override {}

    private:
        const std::size_t capacity_;
        const std::atomic<std::uint64_t>* step_; // the publisher's; read only while open
        std::function<void()> wake_;
        std::deque<protocol::log_record> pending_;
        std::size_t dropped_ = 0;
    };

    result<std::unique_ptr<diagnostics_publisher>> diagnostics_publisher::create(
        network::session& session, threading::thread_pool& pool, diagnostics_options options)
    {
        std::unique_ptr<diagnostics_publisher> publisher{ new diagnostics_publisher{ session, std::move(options) } };
        auto queue = application::work_queue::start(pool, "world-diagnostics", "world");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        publisher->queue_ = std::move(*queue);
        publisher->queue_->run([] { publishing_thread = true; });
        if (auto added = log::add_output(publisher->sink_); !added)
        {
            return std::unexpected{ std::move(added).error() };
        }
        return publisher;
    }

    diagnostics_publisher::diagnostics_publisher(network::session& session, diagnostics_options options) :
        session_{ session },
        options_{ std::move(options) },
        sink_{ std::make_shared<log_sink>(options_.log_capacity, step_) }
    {}

    diagnostics_publisher::~diagnostics_publisher()
    {
        log::remove_output(sink_);
        if (queue_)
        {
            unbind();
            queue_->run([] { publishing_thread = false; }); // the pool's threads are reused
            queue_->stop();
        }
    }

    result<void> diagnostics_publisher::bind(const std::string_view session_id)
    {
        unbind();
        auto log_key = keys::world_log(session_id, options_.world_id);
        if (!log_key)
        {
            return std::unexpected{ std::move(log_key).error() };
        }
        auto telemetry_key = keys::world_telemetry(session_id, options_.world_id);
        if (!telemetry_key)
        {
            return std::unexpected{ std::move(telemetry_key).error() };
        }
        auto log = session_.declare_publisher(*log_key, best_effort);
        if (!log)
        {
            return std::unexpected{ std::move(log).error() };
        }
        auto telemetry = session_.declare_publisher(*telemetry_key, best_effort);
        if (!telemetry)
        {
            return std::unexpected{ std::move(telemetry).error() };
        }
        queue_->run(
            [&]
            {
                log_.emplace(std::move(*log));
                telemetry_.emplace(std::move(*telemetry));
                log_sequence_ = 0;
                telemetry_sequence_ = 0;
            });
        sink_->open([this] { queue_->post([this] { flush_log(); }); });
        if (options_.telemetry)
        {
            queue_->post([this] { publish_telemetry(); });
        }
        return {};
    }

    void diagnostics_publisher::unbind()
    {
        queue_->run(
            [this]
            {
                flush_log();
                if (telemetry_timer_)
                {
                    queue_->cancel(*telemetry_timer_);
                    telemetry_timer_.reset();
                }
                log_.reset();
                telemetry_.reset();
            });
        sink_->open(nullptr);
        step_ = protocol::no_step;
    }

    void diagnostics_publisher::step_started(const std::uint64_t step)
    {
        step_ = step;
    }

    void diagnostics_publisher::step_ended()
    {
        step_ = protocol::no_step;
    }

    void diagnostics_publisher::flush_log()
    {
        auto [records, dropped] = sink_->take();
        if (!log_)
        {
            return;
        }
        if (dropped > 0)
        {
            records.push_back(
                { .timestamp_ns = nanoseconds(std::chrono::system_clock::now()),
                  .level = protocol::log_level::warn,
                  .logger = "world",
                  .message = std::format("{} log records weren't sent: too many at once", dropped) });
        }
        for (const protocol::log_record& record : records)
        {
            if (auto frame = network::encode_message(log_sequence_++, record))
            {
                (void)log_->put(std::move(*frame)); // best effort
            }
        }
    }

    void diagnostics_publisher::publish_telemetry()
    {
        telemetry_timer_.reset();
        if (!telemetry_)
        {
            return;
        }
        const protocol::telemetry message{ .timestamp_ns = nanoseconds(std::chrono::system_clock::now()),
                                           .counters = options_.telemetry() };
        if (auto frame = network::encode_message(telemetry_sequence_++, message))
        {
            (void)telemetry_->put(std::move(*frame)); // best effort
        }
        telemetry_timer_ = queue_->post_after(options_.telemetry_interval, [this] { publish_telemetry(); });
    }
} // namespace avis::world
