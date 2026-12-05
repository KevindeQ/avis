#include "avis/network/session.h"

#include "avis/detail/check.h"
#include "avis/log.h"
#include "avis/network/declarations.h"
#include "avis/network/error.h"
#include "avis/network/session_state.h"
#include "avis/network/zenoh_configuration.h"
#include "avis/network/zenoh_log.h"
#include "avis/runtime.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <thread>
#include <utility>

namespace avis::network
{
    namespace detail
    {
        namespace
        {
            thread_local const handler_scope* current_handler_scope = nullptr;
        } // namespace

        std::optional<std::uint64_t>
            register_declaration(session_state& state, std::move_only_function<void()> undeclare)
        {
            const std::scoped_lock lock{ state.mutex };
            if (state.closed)
            {
                return std::nullopt;
            }
            const std::uint64_t id = state.next_declaration++;
            state.declarations.emplace(id, std::move(undeclare));
            return id;
        }

        bool unregister_declaration(session_state& state, const std::uint64_t id)
        {
            const std::scoped_lock lock{ state.mutex };
            return state.declarations.erase(id) > 0;
        }

        handler_scope::handler_scope(const session_state& state) noexcept :
            state_{ &state },
            previous_{ current_handler_scope }
        {
            current_handler_scope = this;
        }

        handler_scope::~handler_scope()
        {
            current_handler_scope = previous_;
        }

        bool handler_scope::inside(const session_state& state) noexcept
        {
            for (const handler_scope* scope = current_handler_scope; scope != nullptr; scope = scope->previous_)
            {
                if (scope->state_ == &state)
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace detail

    namespace
    {
        struct locator_parts
        {
            std::string_view protocol;
            std::string_view host; // without brackets for IPv6
        };

        // "<protocol>/<address>[?<metadata>][#<config>]", address "<host>:<port>" or "[<ipv6>]:<port>"
        locator_parts split_locator(const std::string_view locator)
        {
            const auto slash = locator.find('/');
            if (slash == std::string_view::npos)
            {
                return {};
            }
            std::string_view address = locator.substr(slash + 1);
            address = address.substr(0, address.find_first_of("?#"));

            std::string_view host = address;
            if (address.starts_with('['))
            {
                host = address.substr(1, address.find(']') - 1);
            }
            else if (const auto colon = address.rfind(':'); colon != std::string_view::npos)
            {
                host = address.substr(0, colon);
            }
            return { .protocol = locator.substr(0, slash), .host = host };
        }

        bool equal_ignoring_case(const std::string_view left, const std::string_view right)
        {
            return std::ranges::equal(
                left,
                right,
                [](const char a, const char b)
                { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
        }

        bool is_loopback(const std::string_view host)
        {
            return host.starts_with("127.") || host == "::1" || host.starts_with("::ffff:127.") ||
                   equal_ignoring_case(host, "localhost");
        }

        // A link whose two ends are on this machine
        bool is_local_link(const std::string_view source, const std::string_view destination)
        {
            const locator_parts local = split_locator(source);
            const locator_parts remote = split_locator(destination);
            if (remote.protocol.starts_with("unixsock") || remote.protocol == "unixpipe" || remote.protocol == "vsock")
            {
                return true;
            }
            if (remote.host.empty())
            {
                return false;
            }
            return is_loopback(remote.host) || equal_ignoring_case(local.host, remote.host);
        }

        error closed_error(const std::string_view what)
        {
            return make_error(network_error_kind::declaration_failed, std::format("{}: the session is closed", what));
        }

        template<typename State>
        std::shared_ptr<State>
            new_declaration(const std::shared_ptr<detail::session_state>& session, const zenoh::KeyExpr& key)
        {
            auto state = std::make_shared<State>();
            state->key = std::string{ key.as_string_view() };
            state->session = session;
            state->session_identity = session.get();
            return state;
        }

        error
            refused(const detail::zenoh_error_capture& capture, const std::string_view what, const std::string_view key)
        {
            return make_error(
                network_error_kind::declaration_failed,
                capture.describe(std::format("Zenoh refused to declare {} on '{}'", what, key)));
        }

        const session_configuration& empty_configuration()
        {
            static const session_configuration configuration;
            return configuration;
        }
    } // namespace

    result<session> session::open(const session_configuration& configuration)
    {
        auto config = detail::make_zenoh_config(configuration);
        if (!config)
        {
            return std::unexpected{ std::move(config).error() };
        }

        // Before the session, so a pool Zenoh can't create fails the open without a session to close
        std::unique_ptr<detail::shared_memory_pool> shared_memory;
        if (configuration.shared_memory.enabled)
        {
            auto pool = detail::shared_memory_pool::create(configuration.shared_memory.provider_size);
            if (!pool)
            {
                return std::unexpected{ std::move(pool).error() };
            }
            shared_memory = *std::move(pool);
        }

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Session zenoh_session =
            zenoh::Session::open(std::move(*config), zenoh::Session::SessionOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ make_error(
                network_error_kind::session_open_failed, capture.describe("Zenoh couldn't open the session")) };
        }

        auto state =
            std::make_shared<detail::session_state>(configuration, std::move(zenoh_session), std::move(shared_memory));
        log::get("network")->debug(
            "opened a {} session {}{}",
            to_string(configuration.mode),
            state->session.get_zid().to_string(),
            state->shared_memory ? std::format(" with a {} byte shared-memory pool", state->shared_memory->size()) :
                                   "");
        return session{ std::move(state) };
    }

    session::session(std::shared_ptr<detail::session_state> state) noexcept : state_{ std::move(state) } {}

    session::session(session&& other) noexcept = default;

    session& session::operator=(session&& other) noexcept
    {
        if (this != &other)
        {
            close();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    session::~session()
    {
        close();
    }

    bool session::is_open() const noexcept
    {
        if (!state_)
        {
            return false;
        }
        const std::scoped_lock lock{ state_->mutex };
        return !state_->closed;
    }

    result<void> session::connect(const std::span<const std::string> locators, const std::chrono::milliseconds timeout)
    {
        if (!is_open())
        {
            return std::unexpected{ make_error(
                network_error_kind::declaration_failed, "connect: the session is closed") };
        }
        if (locators.empty())
        {
            return {};
        }

        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const detail::zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            const std::vector<zenoh::Link> links = state_->session.get_links({}, &status);
            if (status == Z_OK)
            {
                for (const zenoh::Link& link : links)
                {
                    if (std::ranges::find(locators, link.get_dst()) != locators.end())
                    {
                        return {};
                    }
                }
            }

            if (std::chrono::steady_clock::now() >= deadline || !is_open())
            {
                std::string wanted;
                for (const std::string& locator : locators)
                {
                    wanted += wanted.empty() ? locator : ", " + locator;
                }
                return std::unexpected{ make_error(
                    network_error_kind::connect_failed,
                    std::format("connect: no link to {} within {} ms", wanted, timeout.count())) };
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{ 10 });
        }
    }

    result<publisher> session::declare_publisher(const std::string_view key, const publisher_options options)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("declare_publisher") };
        }
        auto expression = detail::make_key_expression(key);
        if (!expression)
        {
            return std::unexpected{ std::move(expression).error() };
        }

        auto state = new_declaration<detail::publisher_state>(state_, *expression);
        state->options = options;

        auto zenoh_options = zenoh::Session::PublisherOptions::create_default();
        zenoh_options.congestion_control =
            options.congestion == congestion_control::block ? Z_CONGESTION_CONTROL_BLOCK : Z_CONGESTION_CONTROL_DROP;
        zenoh_options.reliability =
            options.reliability == reliability::reliable ? Z_RELIABILITY_RELIABLE : Z_RELIABILITY_BEST_EFFORT;

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Publisher declared = state_->session.declare_publisher(*expression, std::move(zenoh_options), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ refused(capture, "a publisher", key) };
        }
        state->object.emplace(std::move(declared));
        if (!detail::register_with_session(*state_, state))
        {
            return std::unexpected{ closed_error("declare_publisher") };
        }
        return publisher{ std::move(state) };
    }

    result<subscriber> session::declare_subscriber(const std::string_view key, message_handler handler)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("declare_subscriber") };
        }
        auto expression = detail::make_key_expression(key);
        if (!expression)
        {
            return std::unexpected{ std::move(expression).error() };
        }

        auto state = new_declaration<detail::subscriber_state>(state_, *expression);
        state->handler = std::move(handler);

        // The closure keeps the state alive while Zenoh may still call it; undeclaring drops the closure. Only a
        // session with shared memory can receive it, and only there is a payload asked whether it's in shared memory:
        // zenoh-c logs an error for each payload that isn't (task 21.3).
        auto on_sample = [state, shared_memory = state_->configuration.shared_memory.enabled](zenoh::Sample& sample)
        {
            state->gate.run(
                state->session_identity,
                [&]
                {
                    std::vector<std::byte> gathered;
                    const std::span<const std::byte> payload =
                        detail::contiguous_payload(sample.get_payload(), gathered);
                    if (shared_memory && detail::is_shared_memory_payload(sample.get_payload()))
                    {
                        detail::shared_memory_statistics().received.fetch_add(1, std::memory_order_relaxed);
                    }
                    state->handler(message_view{ sample.get_keyexpr().as_string_view(), payload });
                });
        };

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Subscriber<void> declared = state_->session.declare_subscriber(
            *expression, std::move(on_sample), [] {}, zenoh::Session::SubscriberOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ refused(capture, "a subscriber", key) };
        }
        {
            const std::scoped_lock lock{ state->mutex };
            state->object.emplace(std::move(declared));
        }
        if (!detail::register_with_session(*state_, state))
        {
            return std::unexpected{ closed_error("declare_subscriber") };
        }
        return subscriber{ std::move(state) };
    }

    result<queryable> session::declare_queryable(const std::string_view key, query_handler handler)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("declare_queryable") };
        }
        auto expression = detail::make_key_expression(key);
        if (!expression)
        {
            return std::unexpected{ std::move(expression).error() };
        }

        auto state = new_declaration<detail::queryable_state>(state_, *expression);
        state->handler = std::move(handler);

        // The handler gets a clone of Zenoh's query, so it can keep it after the callback returns. Zenoh finishes the
        // query (the querier's final, no_reply if nothing was sent) when the last clone is dropped.
        auto on_query = [state](zenoh::Query& query)
        {
            state->gate.run(
                state->session_identity,
                [&]
                {
                    auto received = std::make_unique<detail::incoming_query_state>(query.clone(), state->key);
                    state->handler(detail::incoming_query_access::make(std::move(received)));
                });
        };

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Queryable<void> declared = state_->session.declare_queryable(
            *expression, std::move(on_query), [] {}, zenoh::Session::QueryableOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ refused(capture, "a queryable", key) };
        }
        {
            const std::scoped_lock lock{ state->mutex };
            state->object.emplace(std::move(declared));
        }
        if (!detail::register_with_session(*state_, state))
        {
            return std::unexpected{ closed_error("declare_queryable") };
        }
        return queryable{ std::move(state) };
    }

    query_sender session::query(
        const std::string_view key, message_buffer payload, const std::chrono::milliseconds timeout) const
    {
        return query(runtime::io_context(), key, std::move(payload), timeout);
    }

    query_sender session::query(
        io::io_context& context,
        const std::string_view key,
        message_buffer payload,
        const std::chrono::milliseconds timeout) const
    {
        return query_sender{ state_, context, std::string{ key }, std::move(payload), timeout };
    }

    query_all_sender session::query_all(
        const std::string_view key, message_buffer payload, const std::chrono::milliseconds timeout) const
    {
        return query_all(runtime::io_context(), key, std::move(payload), timeout);
    }

    query_all_sender session::query_all(
        io::io_context& context,
        const std::string_view key,
        message_buffer payload,
        const std::chrono::milliseconds timeout) const
    {
        return query_all_sender{ state_, context, std::string{ key }, std::move(payload), timeout };
    }

    result<liveliness_token> session::declare_liveliness(const std::string_view key)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("declare_liveliness") };
        }
        auto expression = detail::make_key_expression(key);
        if (!expression)
        {
            return std::unexpected{ std::move(expression).error() };
        }

        auto state = new_declaration<detail::liveliness_token_state>(state_, *expression);
        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::LivelinessToken declared = state_->session.liveliness_declare_token(
            *expression, zenoh::Session::LivelinessDeclarationOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ refused(capture, "a liveliness token", key) };
        }
        state->object.emplace(std::move(declared));
        if (!detail::register_with_session(*state_, state))
        {
            return std::unexpected{ closed_error("declare_liveliness") };
        }
        return liveliness_token{ std::move(state) };
    }

    result<liveliness_watch> session::watch_liveliness(const std::string_view key_pattern, liveliness_handler handler)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("watch_liveliness") };
        }
        auto expression = detail::make_key_expression(key_pattern);
        if (!expression)
        {
            return std::unexpected{ std::move(expression).error() };
        }

        auto state = new_declaration<detail::liveliness_watch_state>(state_, *expression);
        state->handler = std::move(handler);

        auto on_sample = [state](zenoh::Sample& sample)
        {
            const liveliness_event event =
                sample.get_kind() == Z_SAMPLE_KIND_DELETE ? liveliness_event::disappeared : liveliness_event::appeared;
            state->gate.run(
                state->session_identity, [&] { state->handler(sample.get_keyexpr().as_string_view(), event); });
        };

        // history: the tokens that exist already are reported as appeared
        auto zenoh_options = zenoh::Session::LivelinessSubscriberOptions::create_default();
        zenoh_options.history = true;

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Subscriber<void> declared = state_->session.liveliness_declare_subscriber(
            *expression, std::move(on_sample), [] {}, std::move(zenoh_options), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ refused(capture, "a liveliness watch", key_pattern) };
        }
        {
            const std::scoped_lock lock{ state->mutex };
            state->object.emplace(std::move(declared));
        }
        if (!detail::register_with_session(*state_, state))
        {
            return std::unexpected{ closed_error("watch_liveliness") };
        }
        return liveliness_watch{ std::move(state) };
    }

    result<message_buffer> session::allocate(const publisher& publisher, const std::size_t size)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("allocate") };
        }
        const auto& declared = publisher.state_;
        if (!declared || !declared->is_declared() || declared->session.lock() != state_)
        {
            return std::unexpected{ make_error(
                network_error_kind::declaration_failed, "allocate: the publisher isn't declared on this session") };
        }

        if (declared->options.shared_memory && state_->shared_memory && size > 0)
        {
            if (auto buffer = state_->shared_memory->try_allocate(size))
            {
                return *std::move(buffer);
            }
            // The pool is full: the heap path works the same, at the cost of a copy for local subscribers
            log::get("network")->debug(
                "allocate: the shared-memory pool is full, {} bytes for '{}' go on the heap", size, declared->key);
        }
        return message_buffer{ size };
    }

    result<message_buffer> session::allocate_reply(const std::size_t size)
    {
        if (!is_open())
        {
            return std::unexpected{ closed_error("allocate_reply") };
        }
        if (state_->shared_memory && size > 0)
        {
            if (auto buffer = state_->shared_memory->try_allocate(size))
            {
                return *std::move(buffer);
            }
            log::get("network")->debug("allocate_reply: the shared-memory pool is full, {} bytes go on the heap", size);
        }
        return message_buffer{ size };
    }

    std::string session::zenoh_id() const
    {
        if (!is_open())
        {
            return {};
        }
        return state_->session.get_zid().to_string();
    }

    std::vector<std::string> session::connected_nodes() const
    {
        std::vector<std::string> ids;
        if (!is_open())
        {
            return ids;
        }

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        for (const zenoh::Id& id : state_->session.get_peers_z_id(&status))
        {
            ids.push_back(id.to_string());
        }
        for (const zenoh::Id& id : state_->session.get_routers_z_id(&status))
        {
            ids.push_back(id.to_string());
        }
        return ids;
    }

    bool session::is_local_peer(const std::string_view zenoh_id) const
    {
        if (!is_open() || zenoh_id.empty())
        {
            return false;
        }

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        const std::vector<zenoh::Link> links = state_->session.get_links({}, &status);
        if (status != Z_OK)
        {
            return false;
        }
        return std::ranges::any_of(
            links,
            [&](const zenoh::Link& link)
            { return link.get_zid().to_string() == zenoh_id && is_local_link(link.get_src(), link.get_dst()); });
    }

    const session_configuration& session::configuration() const noexcept
    {
        return state_ ? state_->configuration : empty_configuration();
    }

    void session::close()
    {
        if (!state_)
        {
            return;
        }
        if (!AVIS_CHECK(
                "network",
                !detail::handler_scope::inside(*state_),
                "session::close: called from one of the session's own handlers, which close would wait for"))
        {
            return;
        }

        std::map<std::uint64_t, std::move_only_function<void()>> declarations;
        {
            const std::scoped_lock lock{ state_->mutex };
            if (state_->closed)
            {
                return;
            }
            state_->closed = true;
            declarations.swap(state_->declarations);
        }

        // Each undeclare waits for its running handlers (13.3, 13.4)
        for (auto& [id, undeclare] : declarations)
        {
            undeclare();
        }

        // What shared memory carried, so a run can tell it was used (task 21.5); the counters are the process's
        if (state_->shared_memory)
        {
            const detail::shared_memory_counters& counters = detail::shared_memory_statistics();
            log::get("network")->info(
                "shared memory: {} buffer(s) taken from the pool, {} on the heap (the pool was full), {} sample(s) "
                "received in shared memory",
                counters.allocated.load(std::memory_order_relaxed),
                counters.fell_back.load(std::memory_order_relaxed),
                counters.received.load(std::memory_order_relaxed));
        }

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        state_->session.close(zenoh::Session::SessionCloseOptions::create_default(), &status);
        if (status != Z_OK)
        {
            log::get("network")->warn("{}", capture.describe("closing the Zenoh session failed"));
        }
    }
} // namespace avis::network
