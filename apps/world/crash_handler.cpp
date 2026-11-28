#include "world/crash_handler.h"

#include "avis/io/error.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <mutex>
#include <string>
#include <system_error>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

// After Windows.h
#include <DbgHelp.h>

namespace avis::world
{
    namespace
    {
        // What install_crash_handler was given; read by the handlers
        struct crash_settings
        {
            std::mutex mutex; // dbghelp isn't thread-safe: one dump at a time
            std::filesystem::path directory;
            std::string prefix{ "world" };
        };

        crash_settings& settings()
        {
            static crash_settings instance;
            return instance;
        }

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
        }

        void report(const result<std::filesystem::path>& dump, const std::string_view what)
        {
            if (dump)
            {
                std::fputs(std::format("avis_world: {}; minidump written to {}\n", what, utf8(*dump)).c_str(), stderr);
            }
            else
            {
                std::fputs(
                    std::format("avis_world: {}; no minidump: {}\n", what, dump.error().message).c_str(), stderr);
            }
            std::fflush(stderr);
        }

        LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* const exception)
        {
            const DWORD code = exception != nullptr && exception->ExceptionRecord != nullptr ?
                                   exception->ExceptionRecord->ExceptionCode :
                                   0;
            std::filesystem::path directory;
            std::string prefix;
            {
                const std::scoped_lock lock{ settings().mutex };
                directory = settings().directory;
                prefix = settings().prefix;
            }
            report(
                write_minidump(directory, prefix, exception),
                std::format("unhandled exception 0x{:08X}", static_cast<unsigned long>(code)));
            return EXCEPTION_EXECUTE_HANDLER; // ends the process with the exception's code
        }

        [[noreturn]] void terminate_handler()
        {
            std::string what = "std::terminate";
            if (const std::exception_ptr current = std::current_exception())
            {
                try
                {
                    std::rethrow_exception(current);
                }
                catch (const std::exception& exception)
                {
                    what = std::format("uncaught exception: {}", exception.what());
                }
                catch (...)
                {
                    what = "uncaught exception of unknown type";
                }
            }
            std::filesystem::path directory;
            std::string prefix;
            {
                const std::scoped_lock lock{ settings().mutex };
                directory = settings().directory;
                prefix = settings().prefix;
            }
            report(write_minidump(directory, prefix), what);
            std::abort();
        }
    } // namespace

    void install_crash_handler(const std::filesystem::path& directory, const std::string_view prefix)
    {
        {
            const std::scoped_lock lock{ settings().mutex };
            settings().directory = directory;
            settings().prefix = std::string{ prefix };
        }
        SetUnhandledExceptionFilter(unhandled_exception_filter);
        std::set_terminate(terminate_handler);
    }

    result<std::filesystem::path> write_minidump(
        const std::filesystem::path& directory, const std::string_view prefix, void* const exception_pointers)
    {
        std::error_code status;
        std::filesystem::create_directories(directory, status);
        if (status)
        {
            return std::unexpected{ io::make_error(
                io::error_kind::system_error,
                std::format("couldn't create {}: {}", utf8(directory), status.message())) };
        }

        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        const std::filesystem::path path =
            directory / std::format("{}_{:%Y%m%d_%H%M%S}_{}.dmp", prefix, now, GetCurrentProcessId());

        const HANDLE file =
            CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            const std::error_code code{ static_cast<int>(GetLastError()), std::system_category() };
            return std::unexpected{ io::make_error(
                io::error_kind::system_error, std::format("couldn't create {}: {}", utf8(path), code.message())) };
        }

        MINIDUMP_EXCEPTION_INFORMATION exception_information{
            .ThreadId = GetCurrentThreadId(),
            .ExceptionPointers = static_cast<EXCEPTION_POINTERS*>(exception_pointers),
            .ClientPointers = FALSE,
        };
        constexpr auto dump_type = static_cast<MINIDUMP_TYPE>(
            MiniDumpWithDataSegs | MiniDumpWithHandleData | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
            MiniDumpWithIndirectlyReferencedMemory);

        BOOL written = FALSE;
        DWORD failure = 0;
        {
            const std::scoped_lock lock{ settings().mutex };
            written = MiniDumpWriteDump(
                GetCurrentProcess(),
                GetCurrentProcessId(),
                file,
                dump_type,
                exception_pointers != nullptr ? &exception_information : nullptr,
                nullptr,
                nullptr);
            failure = written ? 0 : GetLastError();
        }
        CloseHandle(file);
        if (!written)
        {
            std::filesystem::remove(path, status);
            // MiniDumpWriteDump reports an HRESULT through GetLastError
            const std::error_code code{ static_cast<int>(failure), std::system_category() };
            return std::unexpected{ io::make_error(
                io::error_kind::system_error, std::format("couldn't write {}: {}", utf8(path), code.message())) };
        }
        return path;
    }
} // namespace avis::world
