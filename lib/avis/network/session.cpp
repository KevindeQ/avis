#include "avis/network/session.h"

#include "avis/detail/check.h"
#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/session_state.h"
#include "avis/network/zenoh_configuration.h"
#include "avis/network/zenoh_log.h"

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

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::Session zenoh_session =
            zenoh::Session::open(std::move(*config), zenoh::Session::SessionOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ make_error(
                network_error_kind::session_open_failed, capture.describe("Zenoh couldn't open the session")) };
        }

        auto state = std::make_shared<detail::session_state>(configuration, std::move(zenoh_session));
        log::get("network")->debug(
            "opened a {} session {}", to_string(configuration.mode), state->session.get_zid().to_string());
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

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        state_->session.close(zenoh::Session::SessionCloseOptions::create_default(), &status);
        if (status != Z_OK)
        {
            log::get("network")->warn("{}", capture.describe("closing the Zenoh session failed"));
        }
    }
} // namespace avis::network
