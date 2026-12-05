#include "world/zenoh_host_channel.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <exec/async_scope.hpp>
#include <stdexec/execution.hpp>

#include <format>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace avis::world
{
    namespace
    {
        namespace keys = network::keys;
        namespace wh = network::protocol::world_host;
        using clock = std::chrono::steady_clock;

        // A completion to run once the lock is released
        struct deferred_completion
        {
            phase_completion done;
            phase_outcome outcome;
        };

        // A query to send once the lock is released (a query that fails as it starts completes inline)
        struct deferred_launch
        {
            std::uint64_t generation = 0;
            wh::host_phase kind = wh::host_phase::advance;
            network::message_buffer payload;
        };

        void run(std::vector<deferred_completion>& completions)
        {
            for (deferred_completion& completion : completions)
            {
                completion.done(std::move(completion.outcome));
            }
            completions.clear();
        }

        template<typename Reply>
        phase_outcome decode_reply(const network::message_buffer& frame)
        {
            auto decoded = network::decode_message<Reply>(frame.span());
            if (!decoded)
            {
                return { .kind = phase_outcome_kind::failed,
                         .message = std::format("the reply doesn't decode: {}", decoded.error().message) };
            }
            return { .kind = phase_outcome_kind::replied, .reply = std::move(decoded->second) };
        }
    } // namespace

    struct zenoh_host_channel::core : std::enable_shared_from_this<core>
    {
        // The phase sent last, until the next one replaces it
        struct phase
        {
            std::uint64_t generation = 0;
            wh::host_phase kind = wh::host_phase::advance;
            std::uint64_t step = 0;
            network::message_buffer payload; // the encoded request, sent again on a retry
            clock::time_point started;
            phase_completion done; // empty once completed
            std::optional<phase_outcome> late; // a reply that came after an unresponsive completion
            std::uint64_t timer = 0;
        };

        core(network::session& s, application::work_queue& t, zenoh_host_channel_options o) :
            session{ &s },
            timers{ &t },
            options{ std::move(o) },
            activity{ options.host_communication_timeout, options.debug_mode }
        {}

        network::session* session;
        application::work_queue* timers;
        zenoh_host_channel_options options;
        std::string advance_key;
        std::string observe_key;

        mutable std::mutex mutex;
        host_activity activity;
        std::optional<wh::host_status> last_status;
        bool token_lost = false; // outside debug mode: lost for good
        bool suspended = false; // in debug mode, the token gone
        std::optional<phase> pending;
        std::uint64_t next_generation = 1;
        bool stopping = false;

        exec::async_scope scope;
        std::optional<network::subscriber> status_subscriber;
        std::optional<network::subscriber> stream_subscriber;
        std::optional<network::liveliness_watch> token_watch;

        // ---- Phases

        void begin(
            const wh::host_phase kind,
            const std::uint64_t step,
            result<network::message_buffer> payload,
            phase_completion done)
        {
            std::vector<deferred_completion> completions;
            std::vector<deferred_launch> launches;
            {
                const std::scoped_lock lock{ mutex };
                if (pending)
                {
                    timers->cancel(pending->timer);
                    if (pending->done)
                    {
                        // A new phase replaces one still waiting: it ends here, so its completion still runs once
                        completions.push_back(
                            { std::move(pending->done),
                              { .kind = phase_outcome_kind::failed, .message = "replaced by a later phase" } });
                    }
                    pending.reset();
                }
                if (!payload)
                {
                    completions.push_back(
                        { std::move(done),
                          { .kind = phase_outcome_kind::failed,
                            .message = std::format("the request doesn't encode: {}", payload.error().message) } });
                }
                else if (token_lost)
                {
                    completions.push_back({ std::move(done), lost_outcome() });
                }
                else
                {
                    pending.emplace(
                        phase{ .generation = next_generation++,
                               .kind = kind,
                               .step = step,
                               .payload = std::move(*payload),
                               .started = clock::now(),
                               .done = std::move(done) });
                    launches.push_back(launch(*pending));
                    arm(*pending);
                }
            }
            run(completions);
            send(launches);
        }

        void retry(phase_completion done)
        {
            std::vector<deferred_completion> completions;
            std::vector<deferred_launch> launches;
            {
                const std::scoped_lock lock{ mutex };
                if (!pending || pending->done)
                {
                    completions.push_back(
                        { std::move(done),
                          { .kind = phase_outcome_kind::failed, .message = "there's no pending phase to retry" } });
                }
                else if (pending->late)
                {
                    completions.push_back({ std::move(done), *pending->late });
                }
                else if (token_lost)
                {
                    completions.push_back({ std::move(done), lost_outcome() });
                }
                else
                {
                    pending->done = std::move(done);
                    pending->started = clock::now();
                    launches.push_back(launch(*pending));
                    arm(*pending);
                }
            }
            run(completions);
            send(launches);
        }

        // Under the lock: what send() will send
        static deferred_launch launch(const phase& sent)
        {
            return { .generation = sent.generation, .kind = sent.kind, .payload = sent.payload.clone() };
        }

        // Not under the lock
        void send(std::vector<deferred_launch>& launches)
        {
            for (deferred_launch& launched : launches)
            {
                send(launched);
            }
            launches.clear();
        }

        void send(deferred_launch& sent)
        {
            {
                const std::scoped_lock lock{ mutex };
                if (stopping)
                {
                    return;
                }
            }
            const std::string& key = sent.kind == wh::host_phase::advance ? advance_key : observe_key;
            const std::uint64_t generation = sent.generation;
            std::weak_ptr<core> self = weak_from_this();
            scope.spawn(
                session->query(key, std::move(sent.payload), options.query_backstop) |
                stdexec::then(
                    [self, generation](network::message_buffer reply)
                    {
                        if (const auto state = self.lock())
                        {
                            state->on_reply(generation, std::move(reply));
                        }
                    }) |
                stdexec::upon_error(
                    [self, generation]<typename Error>(Error&& error)
                    {
                        const auto state = self.lock();
                        if (!state)
                        {
                            return;
                        }
                        if constexpr (std::is_same_v<std::decay_t<Error>, avis::error>)
                        {
                            state->on_query_error(generation, std::forward<Error>(error));
                        }
                        else
                        {
                            state->on_query_error(
                                generation,
                                network::make_error(
                                    network::network_error_kind::query_failed, "the query failed with an exception"));
                        }
                    }) |
                stdexec::upon_stopped([] {}));
        }

        // Under the lock: the inactivity check at the phase's deadline (none in debug mode)
        void arm(phase& armed)
        {
            const std::optional<clock::time_point> deadline = activity.deadline(armed.started);
            if (!deadline || stopping)
            {
                return;
            }
            const std::uint64_t generation = armed.generation;
            std::weak_ptr<core> self = weak_from_this();
            armed.timer = timers->post_after(
                *deadline - clock::now(),
                [self, generation]
                {
                    if (const auto state = self.lock())
                    {
                        state->check(generation);
                    }
                });
        }

        void check(const std::uint64_t generation)
        {
            std::vector<deferred_completion> completions;
            {
                const std::scoped_lock lock{ mutex };
                if (!pending || pending->generation != generation || !pending->done)
                {
                    return;
                }
                const clock::time_point now = clock::now();
                if (!activity.timed_out(pending->started, now))
                {
                    arm(*pending); // something arrived since: the deadline moved
                    return;
                }
                const auto silence = std::chrono::duration_cast<std::chrono::milliseconds>(
                    activity.silence(now).value_or(now - pending->started));
                completions.push_back(
                    { std::move(pending->done),
                      { .kind = phase_outcome_kind::unresponsive,
                        .message = std::format(
                            "{} silent for {} ms in {} {}",
                            options.host_id,
                            silence.count(),
                            pending->kind == wh::host_phase::advance ? "advance" : "observe",
                            pending->step) } });
            }
            run(completions);
        }

        void on_reply(const std::uint64_t generation, network::message_buffer frame)
        {
            std::vector<deferred_completion> completions;
            {
                const std::scoped_lock lock{ mutex };
                activity.touch(clock::now());
                if (!pending || pending->generation != generation)
                {
                    return; // a phase replaced since
                }
                phase_outcome outcome = pending->kind == wh::host_phase::advance ?
                                            decode_reply<wh::advance_reply>(frame) :
                                            decode_reply<wh::observe_reply>(frame);
                if (pending->done)
                {
                    timers->cancel(pending->timer);
                    completions.push_back({ std::move(pending->done), std::move(outcome) });
                }
                else if (!pending->late)
                {
                    pending->late = std::move(outcome);
                }
            }
            run(completions);
        }

        void on_query_error(const std::uint64_t generation, avis::error error)
        {
            std::vector<deferred_completion> completions;
            std::vector<deferred_launch> launches;
            {
                const std::scoped_lock lock{ mutex };
                if (!pending || pending->generation != generation || !pending->done || stopping)
                {
                    return; // replaced, or already completed: a retry sends it again
                }
                const clock::time_point now = clock::now();
                const bool backstop = network::is_error(error, network::network_error_kind::query_timeout);
                if (backstop && !activity.timed_out(pending->started, now))
                {
                    launches.push_back(launch(*pending)); // the host is alive and still in the phase: ask again
                }
                else if (
                    activity.debug_mode() &&
                    (backstop || network::is_error(error, network::network_error_kind::no_reply)))
                {
                    // Suspended at a breakpoint, or its queryable not reachable meanwhile: ask again a little later
                    std::weak_ptr<core> self = weak_from_this();
                    timers->post_after(
                        options.suspended_retry,
                        [self, generation]
                        {
                            if (const auto state = self.lock())
                            {
                                std::vector<deferred_launch> again;
                                {
                                    const std::scoped_lock lock{ state->mutex };
                                    if (state->pending && state->pending->generation == generation &&
                                        state->pending->done)
                                    {
                                        again.push_back(launch(*state->pending));
                                    }
                                }
                                state->send(again);
                            }
                        });
                }
                else
                {
                    // No reply at all, not even a refusal: the host's queryable is gone with its session. Its token
                    // goes at the same moment, and whichever is seen first, the step is host_lost (02 §8).
                    const bool gone = network::is_error(error, network::network_error_kind::no_reply);
                    timers->cancel(pending->timer);
                    completions.push_back(
                        { std::move(pending->done),
                          gone ? phase_outcome{ .kind = phase_outcome_kind::lost,
                                                .message =
                                                    std::format("{} is gone: {}", options.host_id, error.message) } :
                                 phase_outcome{ .kind = backstop ? phase_outcome_kind::unresponsive :
                                                                   phase_outcome_kind::failed,
                                                .message = error.message } });
                }
            }
            run(completions);
            send(launches);
        }

        phase_outcome lost_outcome() const
        {
            return { .kind = phase_outcome_kind::lost,
                     .message = std::format("{}'s session token disappeared", options.host_id) };
        }

        // ---- Signs of life

        void on_status(const network::message_view sample)
        {
            auto decoded = network::decode_message<wh::host_status>(sample.payload());
            const std::scoped_lock lock{ mutex };
            activity.touch(clock::now());
            if (decoded)
            {
                last_status = std::move(decoded->second);
            }
        }

        void on_stream()
        {
            const std::scoped_lock lock{ mutex };
            activity.touch(clock::now());
        }

        void on_token(const network::liveliness_event event)
        {
            std::vector<deferred_completion> completions;
            std::vector<deferred_launch> launches;
            {
                const std::scoped_lock lock{ mutex };
                if (event == network::liveliness_event::appeared)
                {
                    // Back from a breakpoint: its reply to the pending phase may have gone with its old links, so the
                    // phase is asked again at once (the host holds a repeat or answers from its cache, 02a §3.5)
                    if (suspended && pending && pending->done && !stopping)
                    {
                        launches.push_back(launch(*pending));
                    }
                    suspended = false;
                    activity.touch(clock::now());
                }
                else if (activity.debug_mode())
                {
                    suspended = true; // "suspended?": the phase waits on (02 §8.1)
                }
                else
                {
                    token_lost = true;
                    if (pending && pending->done)
                    {
                        timers->cancel(pending->timer);
                        completions.push_back({ std::move(pending->done), lost_outcome() });
                    }
                }
            }
            run(completions);
            send(launches);
        }

        void shut_down()
        {
            {
                const std::scoped_lock lock{ mutex };
                stopping = true;
                if (pending)
                {
                    timers->cancel(pending->timer);
                }
            }
            status_subscriber.reset();
            stream_subscriber.reset();
            token_watch.reset();
            scope.request_stop();
            stdexec::sync_wait(scope.on_empty());
        }
    };

    result<std::unique_ptr<zenoh_host_channel>> zenoh_host_channel::create(
        network::session& session, application::work_queue& timers, zenoh_host_channel_options options)
    {
        const std::string session_id = options.session_id;
        const std::string host_id = options.host_id;
        auto advance = keys::session_host_rpc(session_id, host_id, keys::host_method::advance);
        auto observe = keys::session_host_rpc(session_id, host_id, keys::host_method::observe);
        auto status = keys::host_status(session_id, host_id);
        auto token = keys::session_host_liveliness(session_id, host_id);
        auto stream = keys::host_scene(session_id, host_id, keys::host_scene_channel{});
        for (const result<std::string>* key : { &advance, &observe, &status, &token, &stream })
        {
            if (!*key)
            {
                return std::unexpected{ key->error() };
            }
        }
        // Every channel of the host's scene stream: avis/{session}/host/{host_id}/scene/*
        std::string streams = *stream;
        streams.replace(streams.rfind('/') + 1, std::string::npos, "*");

        auto state = std::make_shared<core>(session, timers, std::move(options));
        state->advance_key = std::move(*advance);
        state->observe_key = std::move(*observe);
        core* raw = state.get(); // the declarations are undeclared before the state goes

        auto status_subscriber =
            session.declare_subscriber(*status, [raw](const network::message_view sample) { raw->on_status(sample); });
        if (!status_subscriber)
        {
            return std::unexpected{ status_subscriber.error() };
        }
        state->status_subscriber.emplace(std::move(*status_subscriber));
        auto stream_subscriber =
            session.declare_subscriber(streams, [raw](const network::message_view) { raw->on_stream(); });
        if (!stream_subscriber)
        {
            state->shut_down();
            return std::unexpected{ stream_subscriber.error() };
        }
        state->stream_subscriber.emplace(std::move(*stream_subscriber));
        auto watch = session.watch_liveliness(
            *token, [raw](std::string_view, const network::liveliness_event event) { raw->on_token(event); });
        if (!watch)
        {
            state->shut_down();
            return std::unexpected{ watch.error() };
        }
        state->token_watch.emplace(std::move(*watch));
        return std::unique_ptr<zenoh_host_channel>{ new zenoh_host_channel{ std::move(state) } };
    }

    zenoh_host_channel::zenoh_host_channel(std::shared_ptr<core> state) noexcept : core_{ std::move(state) } {}

    zenoh_host_channel::~zenoh_host_channel()
    {
        core_->shut_down();
    }

    void zenoh_host_channel::advance(wh::advance_request request, phase_completion done)
    {
        core_->begin(
            wh::host_phase::advance,
            request.step_index,
            network::encode_message(request.step_index, request),
            std::move(done));
    }

    void zenoh_host_channel::observe(wh::observe_request request, phase_completion done)
    {
        core_->begin(
            wh::host_phase::observe,
            request.step_index,
            network::encode_message(request.step_index, request),
            std::move(done));
    }

    void zenoh_host_channel::retry_pending(phase_completion done)
    {
        core_->retry(std::move(done));
    }

    host_channel_status zenoh_host_channel::status() const
    {
        const std::scoped_lock lock{ core_->mutex };
        const auto silence = core_->activity.silence(clock::now());
        return { .silence = silence ? std::optional{ std::chrono::duration_cast<std::chrono::milliseconds>(*silence) } :
                                      std::nullopt,
                 .last_status = core_->last_status,
                 .debug_mode = core_->activity.debug_mode(),
                 .suspended = core_->suspended,
                 .lost = core_->token_lost };
    }
} // namespace avis::world
