#include "application/stop_signal.h"

#include "avis/io/error.h"

#include <filesystem>
#include <format>
#include <string>
#include <utility>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace avis::application
{
    namespace
    {
        // How long a console close, logoff or shutdown waits for main to finish before Windows ends the process
        // anyway (Windows allows about 5 s)
        constexpr DWORD console_close_wait_ms = 4'500;

        // The installed signal's events, for the console handler. They're never closed: the handler may still wait
        // for the second while main returns.
        HANDLE stop_event = nullptr;
        HANDLE stopped_event = nullptr; // set when main has shut down

        BOOL WINAPI console_handler(const DWORD control)
        {
            SetEvent(stop_event);
            if (control == CTRL_CLOSE_EVENT || control == CTRL_LOGOFF_EVENT || control == CTRL_SHUTDOWN_EVENT)
            {
                // Returning lets Windows end the process: give main the time to shut down first
                WaitForSingleObject(stopped_event, console_close_wait_ms);
            }
            return TRUE;
        }
    } // namespace

    struct stop_signal::impl
    {
        ~impl()
        {
            SetEvent(stopped_event);
            SetConsoleCtrlHandler(console_handler, FALSE);
        }
    };

    result<stop_signal> stop_signal::install(const std::string_view program)
    {
        if (stop_event == nullptr)
        {
            const std::wstring name =
                std::format(L"Local\\{}_stop_{}", std::filesystem::path{ program }.wstring(), GetCurrentProcessId());
            stop_event = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
            stopped_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        }
        if (stop_event == nullptr || stopped_event == nullptr || !SetConsoleCtrlHandler(console_handler, TRUE))
        {
            return std::unexpected{ io::make_error(
                io::error_kind::system_error,
                std::format("couldn't set up the stop signal (error {})", GetLastError())) };
        }
        return stop_signal{ std::make_unique<impl>() };
    }

    stop_signal::stop_signal(std::unique_ptr<impl> state) noexcept : impl_{ std::move(state) } {}

    stop_signal::~stop_signal() = default;

    stop_signal::stop_signal(stop_signal&&) noexcept = default;

    stop_signal& stop_signal::operator=(stop_signal&&) noexcept = default;

    void stop_signal::wait() const
    {
        WaitForSingleObject(stop_event, INFINITE);
    }
} // namespace avis::application
