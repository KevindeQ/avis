#include "avis/network/zenoh_log.h"

#include "avis/log.h"
#include "avis/network/zenoh_glue.h"

#include <format>
#include <mutex>
#include <string_view>

namespace avis::network::detail
{
    namespace
    {
        thread_local zenoh_error_capture* current_capture = nullptr;

        // Called by Zenoh, from Rust: nothing may escape
        void forward(const zc_log_severity_t severity, const z_loaned_string_t* message, void* /*context*/) noexcept
        {
            try
            {
                const std::string text =
                    strip_source_locations(std::string_view{ ::z_string_data(message), ::z_string_len(message) });

                const auto logger = log::get("network");
                switch (severity)
                {
                case ZC_LOG_SEVERITY_TRACE:
                    logger->trace("zenoh: {}", text);
                    break;
                case ZC_LOG_SEVERITY_DEBUG:
                    logger->debug("zenoh: {}", text);
                    break;
                case ZC_LOG_SEVERITY_INFO:
                    logger->info("zenoh: {}", text);
                    break;
                case ZC_LOG_SEVERITY_WARN:
                    logger->warn("zenoh: {}", text);
                    break;
                default:
                    if (current_capture != nullptr)
                    {
                        // The failing call returns it as an error; the log keeps it at debug
                        current_capture->append(text);
                        logger->debug("zenoh: {}", text);
                    }
                    else
                    {
                        // A failure on one of Zenoh's own threads, with no caller to report it
                        logger->error("zenoh: {}", text);
                    }
                    break;
                }
            }
            catch (...)
            {
                // Dropped: a log line isn't worth unwinding into Zenoh
            }
        }
    } // namespace

    void install_zenoh_logging()
    {
        static std::once_flag installed;
        std::call_once(
            installed,
            []
            {
                ::zc_owned_closure_log_t closure;
                ::zc_closure_log(&closure, &forward, nullptr, nullptr);
                // Zenoh filters before formatting, so its debug and trace output costs nothing
                ::zc_init_log_with_callback(ZC_LOG_SEVERITY_WARN, ::z_move(closure));
            });
    }

    zenoh_error_capture::zenoh_error_capture() : previous_{ current_capture }
    {
        current_capture = this;
    }

    zenoh_error_capture::~zenoh_error_capture()
    {
        current_capture = previous_;
    }

    const std::string& zenoh_error_capture::text() const noexcept
    {
        return text_;
    }

    std::string zenoh_error_capture::describe(const std::string_view what) const
    {
        if (text_.empty())
        {
            return std::format("{} (Zenoh gave no reason)", what);
        }
        return std::format("{}: {}", what, text_);
    }

    void zenoh_error_capture::append(const std::string_view message)
    {
        if (!text_.empty())
        {
            text_ += "; ";
        }
        text_ += message;
    }

    std::string strip_source_locations(std::string_view message)
    {
        // Zenoh appends " at C:\...\file.rs:86." to messages, sometimes nested inside quoted inner messages
        std::string result;
        result.reserve(message.size());
        while (!message.empty())
        {
            const auto at = message.find(" at ");
            if (at == std::string_view::npos)
            {
                result += message;
                break;
            }

            const auto rs = message.find(".rs:", at);
            std::size_t end = std::string_view::npos;
            if (rs != std::string_view::npos)
            {
                end = rs + 4;
                while (end < message.size() && message[end] >= '0' && message[end] <= '9')
                {
                    ++end;
                }
                // Only a location when the digits follow directly and no space sits between " at " and ".rs:"
                const bool digits = end > rs + 4;
                const bool one_path = message.substr(at + 4, rs - at - 4).find(' ') == std::string_view::npos;
                if (!digits || !one_path)
                {
                    end = std::string_view::npos;
                }
            }

            if (end == std::string_view::npos)
            {
                result += message.substr(0, at + 4);
                message.remove_prefix(at + 4);
                continue;
            }

            result += message.substr(0, at);
            if (end < message.size() && message[end] == '.')
            {
                ++end;
            }
            message.remove_prefix(end);
        }
        return result;
    }
} // namespace avis::network::detail
