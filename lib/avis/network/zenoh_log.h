#ifndef AVIS_NETWORK_ZENOH_LOG_H
#define AVIS_NETWORK_ZENOH_LOG_H

// Private: Zenoh's log output and the reasons behind its failures. zenoh-c returns bare result codes; the reason
// (an endpoint it can't resolve, a configuration value it rejects) only reaches its log, on the thread that made the
// call. Every network call that can fail opens a zenoh_error_capture, and the error it returns carries the captured
// text: "Zenoh: unknown variant `bogus`, expected one of `router`, `peer`, `client`".

#include <string>
#include <string_view>

namespace avis::network::detail
{
    // Routes Zenoh's warnings and errors to the "network" logger, once per process. Called by everything that
    // calls into Zenoh, before it does.
    void install_zenoh_logging();

    // Collects the error messages Zenoh logs on this thread while it's alive. Nests: the innermost capture gets them.
    class zenoh_error_capture
    {
    public:
        zenoh_error_capture();
        ~zenoh_error_capture();

        zenoh_error_capture(const zenoh_error_capture&) = delete;
        zenoh_error_capture& operator=(const zenoh_error_capture&) = delete;

        // The messages so far, joined with "; ", without Zenoh's source locations; empty when Zenoh logged none
        const std::string& text() const noexcept;

        // "<what>: <text>", or "<what> (Zenoh gave no reason)" when there's no text
        std::string describe(std::string_view what) const;

        void append(std::string_view message);

    private:
        std::string text_;
        zenoh_error_capture* previous_ = nullptr;
    };

    // Drops the " at <file>.rs:<line>." suffixes Zenoh adds to its messages
    std::string strip_source_locations(std::string_view message);
} // namespace avis::network::detail

#endif
