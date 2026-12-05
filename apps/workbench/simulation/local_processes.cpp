#include "simulation/local_processes.h"

#include "avis/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <atomic>
#include <format>
#include <system_error>
#include <thread>
#include <utility>
#include <Windows.h>

namespace avis::workbench::simulation
{
    namespace
    {
        constexpr std::string_view logger_name = "workbench";

        std::wstring widen(const std::string_view text)
        {
            if (text.empty())
            {
                return {};
            }
            const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring wide(static_cast<std::size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
            return wide;
        }

        error system_error(const std::string_view what)
        {
            const DWORD code = GetLastError();
            return make_error(
                generic_error_kind::invalid_configuration,
                std::format("{}: {}", what, std::system_category().message(static_cast<int>(code))));
        }

        // Owns a Windows handle
        class handle
        {
        public:
            handle() = default;
            explicit handle(HANDLE value) noexcept : value_{ value == INVALID_HANDLE_VALUE ? nullptr : value } {}
            ~handle()
            {
                reset();
            }
            handle(handle&& other) noexcept : value_{ std::exchange(other.value_, nullptr) } {}
            handle& operator=(handle&& other) noexcept
            {
                if (this != &other)
                {
                    reset();
                    value_ = std::exchange(other.value_, nullptr);
                }
                return *this;
            }
            handle(const handle&) = delete;
            handle& operator=(const handle&) = delete;

            HANDLE get() const noexcept
            {
                return value_;
            }

            explicit operator bool() const noexcept
            {
                return value_ != nullptr;
            }

            void reset() noexcept
            {
                if (value_ != nullptr)
                {
                    CloseHandle(value_);
                    value_ = nullptr;
                }
            }

        private:
            HANDLE value_ = nullptr;
        };

        // A quoted command-line argument (the rules CommandLineToArgvW reads)
        void append_argument(std::wstring& command, const std::wstring& argument)
        {
            if (!command.empty())
            {
                command.push_back(L' ');
            }
            command.push_back(L'"');
            std::size_t backslashes = 0;
            for (const wchar_t character : argument)
            {
                if (character == L'\\')
                {
                    ++backslashes;
                    continue;
                }
                if (character == L'"')
                {
                    command.append(backslashes * 2 + 1, L'\\');
                }
                else
                {
                    command.append(backslashes, L'\\');
                }
                backslashes = 0;
                command.push_back(character);
            }
            command.append(backslashes * 2, L'\\');
            command.push_back(L'"');
        }
    } // namespace

    std::string_view to_string(const local_role role) noexcept
    {
        return role == local_role::world ? "world" : "driver_host";
    }

    std::optional<executable_stamp> stamp_of(const std::filesystem::path& executable)
    {
        std::error_code failed;
        const auto last_write = std::filesystem::last_write_time(executable, failed);
        if (failed)
        {
            return std::nullopt;
        }
        const auto size = std::filesystem::file_size(executable, failed);
        if (failed)
        {
            return std::nullopt;
        }
        return executable_stamp{ .last_write = last_write, .size = size };
    }

    // ---- One running process, its pipes and their readers

    class local_processes::child
    {
    public:
        static result<std::unique_ptr<child>>
            start(local_role role, std::string id, const local_process_paths& paths, const callbacks& handlers)
        {
            std::unique_ptr<child> made{ new child{} };
            made->role_ = role;
            made->id_ = std::move(id);
            made->source_ = role == local_role::world ? std::string{ "world" } : made->id_;
            made->handlers_ = handlers;
            made->stamp_ = stamp_of(paths.executable);
            if (!made->stamp_)
            {
                return std::unexpected{ make_error(
                    generic_error_kind::invalid_configuration,
                    std::format("the local {} '{}' can't be read", to_string(role), paths.executable.string())) };
            }

            // The job kills the process (and anything it starts) when the Workbench goes, however it goes
            made->job_ = handle{ CreateJobObjectW(nullptr, nullptr) };
            if (made->job_)
            {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
                limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                SetInformationJobObject(made->job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            }

            SECURITY_ATTRIBUTES inheritable{ .nLength = sizeof(SECURITY_ATTRIBUTES), .bInheritHandle = TRUE };
            HANDLE out_read = nullptr;
            HANDLE out_write = nullptr;
            HANDLE error_read = nullptr;
            HANDLE error_write = nullptr;
            if (CreatePipe(&out_read, &out_write, &inheritable, 0) == FALSE)
            {
                return std::unexpected{ system_error("the local process's output pipe") };
            }
            handle out_reader{ out_read };
            handle out_writer{ out_write };
            if (CreatePipe(&error_read, &error_write, &inheritable, 0) == FALSE)
            {
                return std::unexpected{ system_error("the local process's error pipe") };
            }
            handle error_reader{ error_read };
            handle error_writer{ error_write };
            SetHandleInformation(out_reader.get(), HANDLE_FLAG_INHERIT, 0);
            SetHandleInformation(error_reader.get(), HANDLE_FLAG_INHERIT, 0);
            handle input{ CreateFileW(
                L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr) };

            std::wstring command;
            append_argument(command, paths.executable.wstring());
            append_argument(command, role == local_role::world ? L"--world-id" : L"--host-id");
            append_argument(command, widen(made->id_));
            if (!paths.configuration.empty())
            {
                append_argument(command, L"--configuration");
                append_argument(command, paths.configuration.wstring());
            }

            STARTUPINFOW startup{ .cb = sizeof(STARTUPINFOW) };
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = input.get();
            startup.hStdOutput = out_writer.get();
            startup.hStdError = error_writer.get();
            PROCESS_INFORMATION process{};
            const std::wstring directory = paths.executable.parent_path().wstring();
            if (CreateProcessW(
                    paths.executable.c_str(),
                    command.data(),
                    nullptr,
                    nullptr,
                    TRUE,
                    CREATE_NO_WINDOW | CREATE_SUSPENDED,
                    nullptr,
                    directory.empty() ? nullptr : directory.c_str(),
                    &startup,
                    &process) == FALSE)
            {
                return std::unexpected{ system_error(
                    std::format("the local {} '{}' didn't start", to_string(role), paths.executable.string())) };
            }
            made->process_ = handle{ process.hProcess };
            made->process_id_ = process.dwProcessId;
            if (made->job_)
            {
                AssignProcessToJobObject(made->job_.get(), made->process_.get());
            }
            ResumeThread(process.hThread);
            CloseHandle(process.hThread);

            // Only the child holds the write ends now, so the readers see the end when it exits
            out_writer.reset();
            error_writer.reset();
            input.reset();
            child* const self = made.get();
            made->error_thread_ =
                std::thread{ [self, pipe = std::move(error_reader)]() mutable { self->read(pipe.get(), true); } };
            made->out_thread_ = std::thread{ [self, pipe = std::move(out_reader)]() mutable
                                             {
                                                 self->read(pipe.get(), false);
                                                 self->finished();
                                             } };
            log::get(logger_name)
                ->info(
                    "local processes: started the {} '{}' as {} (process {})",
                    to_string(role),
                    paths.executable.string(),
                    self->id_,
                    self->process_id_);
            return made;
        }

        ~child()
        {
            stop();
        }

        child(const child&) = delete;
        child& operator=(const child&) = delete;

        void stop()
        {
            stopping_ = true;
            if (process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT)
            {
                if (job_)
                {
                    TerminateJobObject(job_.get(), 1);
                }
                TerminateProcess(process_.get(), 1);
                WaitForSingleObject(process_.get(), 5000);
            }
            if (out_thread_.joinable())
            {
                out_thread_.join();
            }
            if (error_thread_.joinable())
            {
                error_thread_.join();
            }
        }

        bool running() const
        {
            return process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT;
        }

        std::optional<std::uint32_t> exit_code() const
        {
            DWORD code = 0;
            if (!process_ || running() || GetExitCodeProcess(process_.get(), &code) == FALSE)
            {
                return std::nullopt;
            }
            return static_cast<std::uint32_t>(code);
        }

        local_role role() const noexcept
        {
            return role_;
        }

        const std::string& id() const noexcept
        {
            return id_;
        }

        std::uint32_t process_id() const noexcept
        {
            return process_id_;
        }

        const std::optional<executable_stamp>& stamp() const noexcept
        {
            return stamp_;
        }

    private:
        child() = default;

        void read(HANDLE pipe, const bool error)
        {
            std::string pending;
            char buffer[4096];
            DWORD count = 0;
            while (ReadFile(pipe, buffer, sizeof(buffer), &count, nullptr) != FALSE && count > 0)
            {
                pending.append(buffer, count);
                std::size_t start = 0;
                for (std::size_t end = pending.find('\n'); end != std::string::npos; end = pending.find('\n', start))
                {
                    std::string line = pending.substr(start, end - start);
                    if (!line.empty() && line.back() == '\r')
                    {
                        line.pop_back();
                    }
                    emit(error, std::move(line));
                    start = end + 1;
                }
                pending.erase(0, start);
            }
            if (!pending.empty())
            {
                emit(error, std::move(pending));
            }
        }

        void emit(const bool error, std::string line)
        {
            if (handlers_.line)
            {
                handlers_.line(source_, error, std::move(line));
            }
        }

        // Its output ended: it exited (or closed it). Reported unless it was asked to end.
        void finished()
        {
            WaitForSingleObject(process_.get(), INFINITE);
            if (stopping_)
            {
                return;
            }
            DWORD code = 0;
            GetExitCodeProcess(process_.get(), &code);
            log::get(logger_name)->warn("local processes: the {} {} exited with code {}", to_string(role_), id_, code);
            if (handlers_.exited)
            {
                handlers_.exited(role_, source_, static_cast<std::uint32_t>(code));
            }
        }

        local_role role_ = local_role::world;
        std::string id_;
        std::string source_;
        callbacks handlers_;
        std::optional<executable_stamp> stamp_;
        handle job_;
        handle process_;
        std::uint32_t process_id_ = 0;
        std::atomic<bool> stopping_{ false };
        std::thread out_thread_;
        std::thread error_thread_;
    };

    // ---- local_processes

    local_processes::local_processes(local_processes_settings settings, callbacks handlers) :
        settings_{ std::move(settings) },
        handlers_{ std::move(handlers) }
    {}

    local_processes::~local_processes()
    {
        stop();
    }

    result<void> local_processes::start(const local_role role, const std::string& id)
    {
        std::unique_ptr<child>& slot = role == local_role::world ? world_ : driver_host_;
        slot.reset(); // stops the one before
        auto started =
            child::start(role, id, role == local_role::world ? settings_.world : settings_.driver_host, handlers_);
        if (!started)
        {
            return std::unexpected{ std::move(started).error() };
        }
        slot = std::move(*started);
        return {};
    }

    result<std::vector<local_start>>
        local_processes::ensure(std::optional<std::string> host_id, std::vector<local_start>* started)
    {
        std::vector<local_start> done;
        const auto check = [&](const local_role role, const std::string& id) -> result<void>
        {
            const local_process_paths& paths = role == local_role::world ? settings_.world : settings_.driver_host;
            if (paths.executable.empty())
            {
                return {};
            }
            const std::unique_ptr<child>& current = role == local_role::world ? world_ : driver_host_;
            std::string reason;
            if (current == nullptr)
            {
                reason = "not running";
            }
            else if (!current->running())
            {
                reason = std::format("exited with code {}", current->exit_code().value_or(0));
            }
            else if (current->id() != id)
            {
                reason = "host id changed";
            }
            else if (stamp_of(paths.executable) != current->stamp())
            {
                reason = "executable changed";
            }
            else
            {
                return {};
            }
            const bool restarted = current != nullptr;
            if (auto made = start(role, id); !made)
            {
                return made;
            }
            done.push_back({ .role = role, .id = id, .restarted = restarted, .reason = std::move(reason) });
            if (started != nullptr)
            {
                *started = done;
            }
            return {};
        };

        if (auto world = check(local_role::world, std::string{ local_world_id }); !world)
        {
            return std::unexpected{ std::move(world).error() };
        }
        if (host_id && !host_id->empty())
        {
            if (auto host = check(local_role::driver_host, *host_id); !host)
            {
                return std::unexpected{ std::move(host).error() };
            }
        }
        return done;
    }

    void local_processes::stop()
    {
        driver_host_.reset();
        world_.reset();
    }

    std::vector<local_status> local_processes::statuses() const
    {
        std::vector<local_status> out;
        for (const child* process : { world_.get(), driver_host_.get() })
        {
            if (process == nullptr)
            {
                continue;
            }
            const bool running = process->running();
            out.push_back(
                { .role = process->role(),
                  .id = process->id(),
                  .running = running,
                  .process_id = running ? process->process_id() : 0,
                  .exit_code = process->exit_code() });
        }
        return out;
    }
} // namespace avis::workbench::simulation
