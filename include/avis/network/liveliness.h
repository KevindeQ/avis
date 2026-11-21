#ifndef AVIS_NETWORK_LIVELINESS_H
#define AVIS_NETWORK_LIVELINESS_H

// Liveliness (docs/design/02-communication.md §3, §8): a process declares a token on its key while it runs, and
// watchers see it appear and disappear. A token disappears when it's undeclared, when its session closes, and when its
// session falls silent for longer than the lease (a crash).
//
// liveliness_watch's handler runs on a Zenoh thread with the same rules as a subscriber's (subscriber.h): one call at
// a time, keep it short, no calls after the watch is destroyed. A watch also reports the tokens that already exist
// when it's declared, so a Workbench that starts after a World still sees it.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace avis::network
{
    namespace detail
    {
        struct liveliness_token_state;
        struct liveliness_watch_state;
    } // namespace detail

    enum class liveliness_event : std::uint8_t
    {
        appeared,
        disappeared
    };

    std::string_view to_string(liveliness_event event) noexcept;

    using liveliness_handler = std::move_only_function<void(std::string_view key, liveliness_event event)>;

    // Undeclared on destruction, or when its session closes
    class liveliness_token
    {
    public:
        liveliness_token(liveliness_token&& other) noexcept;
        liveliness_token& operator=(liveliness_token&& other) noexcept;
        liveliness_token(const liveliness_token&) = delete;
        liveliness_token& operator=(const liveliness_token&) = delete;
        ~liveliness_token();

        const std::string& key() const noexcept;
        bool is_declared() const noexcept;

    private:
        friend class session;

        explicit liveliness_token(std::shared_ptr<detail::liveliness_token_state> state) noexcept;
        void undeclare() noexcept;

        std::shared_ptr<detail::liveliness_token_state> state_;
    };

    class liveliness_watch
    {
    public:
        liveliness_watch(liveliness_watch&& other) noexcept;
        liveliness_watch& operator=(liveliness_watch&& other) noexcept;
        liveliness_watch(const liveliness_watch&) = delete;
        liveliness_watch& operator=(const liveliness_watch&) = delete;
        ~liveliness_watch();

        const std::string& key() const noexcept;
        bool is_declared() const noexcept;

    private:
        friend class session;

        explicit liveliness_watch(std::shared_ptr<detail::liveliness_watch_state> state) noexcept;
        void undeclare() noexcept;

        std::shared_ptr<detail::liveliness_watch_state> state_;
    };
} // namespace avis::network

#endif
