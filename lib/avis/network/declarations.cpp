#include "avis/network/declarations.h"

#include "avis/network/error.h"
#include "avis/network/message_buffer_storage.h"

#include <algorithm>
#include <format>
#include <utility>

namespace avis::network
{
    namespace detail
    {
        result<zenoh::KeyExpr> make_key_expression(const std::string_view key)
        {
            install_zenoh_logging();
            const zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            zenoh::KeyExpr expression{ key, true, &status };
            if (status != Z_OK)
            {
                return std::unexpected{ make_error(
                    network_error_kind::invalid_key_expression,
                    capture.describe(std::format("Zenoh rejected the key expression '{}'", key))) };
            }
            return expression;
        }

        std::span<const std::byte> contiguous_payload(const zenoh::Bytes& payload, std::vector<std::byte>& gathered)
        {
            if (const auto slice = payload.get_contiguous_view())
            {
                return { reinterpret_cast<const std::byte*>(slice->data), slice->len };
            }

            gathered.clear();
            gathered.reserve(payload.size());
            auto slices = payload.slice_iter();
            for (auto slice = slices.next(); slice.has_value(); slice = slices.next())
            {
                const auto* const begin = reinterpret_cast<const std::byte*>(slice->data);
                gathered.insert(gathered.end(), begin, begin + slice->len);
            }
            return gathered;
        }
    } // namespace detail

    namespace
    {
        const std::string& no_key()
        {
            static const std::string empty;
            return empty;
        }
    } // namespace

    // publisher

    publisher::publisher(std::shared_ptr<detail::publisher_state> state) noexcept : state_{ std::move(state) } {}

    publisher::publisher(publisher&& other) noexcept = default;

    publisher& publisher::operator=(publisher&& other) noexcept
    {
        if (this != &other)
        {
            undeclare();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    publisher::~publisher()
    {
        undeclare();
    }

    void publisher::undeclare() noexcept
    {
        detail::undeclare_declaration(state_);
    }

    result<void> publisher::put(message_buffer payload)
    {
        if (!state_)
        {
            return std::unexpected{ make_error(network_error_kind::declaration_failed, "put: no publisher") };
        }

        zenoh::Bytes bytes = detail::message_buffer_access::into_bytes(std::move(payload));
        const std::scoped_lock lock{ state_->mutex };
        if (!state_->object)
        {
            return std::unexpected{ make_error(
                network_error_kind::declaration_failed,
                std::format("put: the publisher on '{}' is undeclared", state_->key)) };
        }

        const detail::zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        state_->object->put(std::move(bytes), zenoh::Publisher::PutOptions::create_default(), &status);
        if (status != Z_OK)
        {
            return std::unexpected{ make_error(
                network_error_kind::publish_failed,
                capture.describe(std::format("Zenoh refused a put on '{}'", state_->key))) };
        }
        return {};
    }

    const std::string& publisher::key() const noexcept
    {
        return state_ ? state_->key : no_key();
    }

    const publisher_options& publisher::options() const noexcept
    {
        static const publisher_options defaults;
        return state_ ? state_->options : defaults;
    }

    bool publisher::is_declared() const noexcept
    {
        return state_ && state_->is_declared();
    }

    // subscriber

    subscriber::subscriber(std::shared_ptr<detail::subscriber_state> state) noexcept : state_{ std::move(state) } {}

    subscriber::subscriber(subscriber&& other) noexcept = default;

    subscriber& subscriber::operator=(subscriber&& other) noexcept
    {
        if (this != &other)
        {
            undeclare();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    subscriber::~subscriber()
    {
        undeclare();
    }

    void subscriber::undeclare() noexcept
    {
        detail::undeclare_declaration(state_);
    }

    const std::string& subscriber::key() const noexcept
    {
        return state_ ? state_->key : no_key();
    }

    bool subscriber::is_declared() const noexcept
    {
        return state_ && state_->is_declared();
    }

    // liveliness

    std::string_view to_string(const liveliness_event event) noexcept
    {
        switch (event)
        {
        case liveliness_event::appeared:
            return "appeared";
        case liveliness_event::disappeared:
            return "disappeared";
        }
        return "unknown";
    }

    liveliness_token::liveliness_token(std::shared_ptr<detail::liveliness_token_state> state) noexcept :
        state_{ std::move(state) }
    {}

    liveliness_token::liveliness_token(liveliness_token&& other) noexcept = default;

    liveliness_token& liveliness_token::operator=(liveliness_token&& other) noexcept
    {
        if (this != &other)
        {
            undeclare();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    liveliness_token::~liveliness_token()
    {
        undeclare();
    }

    void liveliness_token::undeclare() noexcept
    {
        detail::undeclare_declaration(state_);
    }

    const std::string& liveliness_token::key() const noexcept
    {
        return state_ ? state_->key : no_key();
    }

    bool liveliness_token::is_declared() const noexcept
    {
        return state_ && state_->is_declared();
    }

    liveliness_watch::liveliness_watch(std::shared_ptr<detail::liveliness_watch_state> state) noexcept :
        state_{ std::move(state) }
    {}

    liveliness_watch::liveliness_watch(liveliness_watch&& other) noexcept = default;

    liveliness_watch& liveliness_watch::operator=(liveliness_watch&& other) noexcept
    {
        if (this != &other)
        {
            undeclare();
            state_ = std::move(other.state_);
        }
        return *this;
    }

    liveliness_watch::~liveliness_watch()
    {
        undeclare();
    }

    void liveliness_watch::undeclare() noexcept
    {
        detail::undeclare_declaration(state_);
    }

    const std::string& liveliness_watch::key() const noexcept
    {
        return state_ ? state_->key : no_key();
    }

    bool liveliness_watch::is_declared() const noexcept
    {
        return state_ && state_->is_declared();
    }
} // namespace avis::network
