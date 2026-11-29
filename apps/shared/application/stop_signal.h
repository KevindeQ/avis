#ifndef AVIS_SHARED_APPLICATION_STOP_SIGNAL_H
#define AVIS_SHARED_APPLICATION_STOP_SIGNAL_H

// What ends a headless application: Ctrl+C, Ctrl+Break, closing the console, logoff and shutdown, or another process
// that sets the event Local\<program>_stop_<pid> (a launcher without a console to send Ctrl+C to, 12 §13). Windows
// types stay in the .cpp.

#include "avis/error.h"

#include <memory>
#include <string_view>

namespace avis::application
{
    class stop_signal
    {
    public:
        // Installs the console handler and creates the event. At most one per process at a time; from main, before
        // starting threads.
        static result<stop_signal> install(std::string_view program);

        // Removes the handler, and lets a console close that waits for main go on: destroy it last
        ~stop_signal();

        stop_signal(stop_signal&&) noexcept;
        stop_signal& operator=(stop_signal&&) noexcept;

        // Blocks until the process is asked to stop
        void wait() const;

    private:
        struct impl;
        explicit stop_signal(std::unique_ptr<impl> state) noexcept;

        std::unique_ptr<impl> impl_;
    };
} // namespace avis::application

#endif
