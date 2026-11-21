// The shared-memory spike (docs/tasks/13-network.md §13.6, docs/design/02-communication.md §2.1): publishers marked
// shared_memory allocate in Zenoh shared memory, local subscribers map the buffer, and a full pool falls back to the
// heap. The child-process cases run this executable again with one hidden test case selected; it reads its settings
// from the environment and writes what it received to a file.
//
// "[.shared_memory_benchmark]" is the spike's measurement (6 MB between two processes, shared memory against the
// heap path). It is hidden: run it by its tag and read the WARN output.

#include "helpers/network_sessions.h"
#include "helpers/temporary_directory.h"

#include "avis/network/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

// White-box: where a buffer's bytes live, the shared-memory counters and the feature switch
#include "avis/network/message_buffer_storage.h"
#include "avis/network/shared_memory.h"
#include "avis/network/zenoh_glue.h"

#include <catch2/catch_test_macros.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <windows.h>

using namespace std::chrono_literals;

namespace
{
    using avis::network::message_buffer;
    using avis::network::message_view;
    using avis::network::network_error_kind;
    using avis::network::publisher;
    using avis::network::publisher_options;
    using avis::network::session;
    using avis::network::session_configuration;
    using avis::network::subscriber;
    using avis::network::detail::message_buffer_access;
    using avis::network::detail::shared_memory_statistics;

    constexpr std::size_t sample_size = 6'000'000; // 02 §2.1's 6 MB buffer
    constexpr std::size_t word = sizeof(std::uint64_t);

    template<typename T>
    T value_of(avis::result<T> result)
    {
        if (!result)
        {
            FAIL(result.error().message);
        }
        return *std::move(result);
    }

    void require_shared_memory_feature()
    {
        if constexpr (!avis::network::detail::zenoh_has_shared_memory)
        {
            SKIP("the vendored zenoh-c was built without shared memory");
        }
    }

    session_configuration with_shared_memory(
        session_configuration configuration = {}, const std::size_t provider_size = std::size_t{ 64 } << 20)
    {
        configuration.shared_memory.enabled = true;
        configuration.shared_memory.provider_size = provider_size;
        return configuration;
    }

    // Sample layout: word 0 the seed, word 1 the send time (steady_clock nanoseconds, the same clock in every process
    // on Windows), then a pattern from the seed
    std::uint64_t pattern(const std::uint64_t seed, const std::size_t index) noexcept
    {
        return (index * 0x9E37'79B9'7F4A'7C15ull) ^ seed;
    }

    std::uint64_t now_nanoseconds() noexcept
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    void fill(message_buffer& buffer, const std::uint64_t seed)
    {
        auto* const words = reinterpret_cast<std::uint64_t*>(buffer.data());
        const std::size_t count = buffer.size() / word;
        words[0] = seed;
        for (std::size_t index = 2; index < count; ++index)
        {
            words[index] = pattern(seed, index);
        }
    }

    void stamp(message_buffer& buffer) noexcept
    {
        const std::uint64_t sent = now_nanoseconds();
        std::memcpy(buffer.data() + word, &sent, word);
    }

    std::uint64_t word_at(const std::span<const std::byte> payload, const std::size_t index) noexcept
    {
        std::uint64_t value = 0;
        std::memcpy(&value, payload.data() + index * word, word);
        return value;
    }

    // Every word, or (sparse) one word in 4,096, for the benchmark
    bool is_intact(const std::span<const std::byte> payload, const bool sparse = false) noexcept
    {
        if (payload.size() != sample_size)
        {
            return false;
        }
        const std::uint64_t seed = word_at(payload, 0);
        const std::size_t count = payload.size() / word;
        const std::size_t step = sparse ? 4096 : 1;
        for (std::size_t index = 2; index < count; index += step)
        {
            if (word_at(payload, index) != pattern(seed, index))
            {
                return false;
            }
        }
        return word_at(payload, count - 1) == pattern(seed, count - 1);
    }

    message_buffer allocate_sample(session& sending, publisher& sender, const std::uint64_t seed)
    {
        message_buffer buffer = value_of(sending.allocate(sender, sample_size));
        REQUIRE(buffer.size() == sample_size);
        fill(buffer, seed);
        return buffer;
    }

    // What a receiving subscriber saw; written from Zenoh's thread, read on the test thread
    struct reception
    {
        std::atomic<int> received{ 0 };
        std::atomic<int> intact{ 0 };
    };

    subscriber receive_into(session& receiving, const std::string& key, reception& target)
    {
        return value_of(receiving.declare_subscriber(
            key,
            [&target](const message_view sample)
            {
                if (is_intact(sample.payload()))
                {
                    ++target.intact;
                }
                ++target.received;
            }));
    }

    // --- The child process ---------------------------------------------------------------------------------------

    constexpr const char* child_test_name = "shared-memory child process";

    struct child_settings
    {
        std::string connect; // the parent's endpoint
        std::string key; // the samples' key
        std::string ready_key; // the liveliness token the child declares once subscribed
        int count = 1; // samples to wait for
        bool shared_memory = true; // the child session's shared_memory.enabled
        bool sparse = false; // check one word in 4,096 (the benchmark)
        std::filesystem::path result; // where the child writes what it received
    };

    std::optional<std::string> environment(const char* name)
    {
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
        {
            return std::nullopt;
        }
        std::string text{ value };
        std::free(value);
        return text;
    }

    struct child_result
    {
        int received = 0;
        int intact = 0;
        int shared = 0; // samples received in shared memory
        double cpu_milliseconds = 0; // the child's CPU time from the first sample to the last
        std::vector<double> latency_microseconds;
    };

    double process_cpu_milliseconds(const HANDLE process)
    {
        FILETIME created{};
        FILETIME exited{};
        FILETIME kernel{};
        FILETIME user{};
        if (GetProcessTimes(process, &created, &exited, &kernel, &user) == 0)
        {
            return 0;
        }
        const auto ticks = [](const FILETIME& time)
        { return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
        return static_cast<double>(ticks(kernel) + ticks(user)) / 10'000.0; // 100 ns ticks
    }

    std::wstring widen(const std::string_view text)
    {
        return std::filesystem::path{ text }.wstring();
    }

    // Runs this executable's hidden child test case with settings in its environment; waits for it to exit
    class child_process
    {
    public:
        child_process(const child_settings& settings, const std::filesystem::path& log)
        {
            std::wstring executable(MAX_PATH, L'\0');
            for (;;)
            {
                const DWORD length =
                    GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
                if (length < executable.size())
                {
                    executable.resize(length);
                    break;
                }
                executable.resize(executable.size() * 2);
            }

            // The parent's environment plus the child's settings
            std::wstring block;
            if (wchar_t* const inherited = GetEnvironmentStringsW())
            {
                for (const wchar_t* entry = inherited; *entry != L'\0'; entry += std::wcslen(entry) + 1)
                {
                    if (!std::wstring_view{ entry }.starts_with(L"AVIS_SHM_CHILD_"))
                    {
                        block.append(entry).push_back(L'\0');
                    }
                }
                FreeEnvironmentStringsW(inherited);
            }
            const auto add = [&](const std::string_view name, const std::string& value)
            { block.append(widen(std::format("{}={}", name, value))).push_back(L'\0'); };
            add("AVIS_SHM_CHILD_CONNECT", settings.connect);
            add("AVIS_SHM_CHILD_KEY", settings.key);
            add("AVIS_SHM_CHILD_READY", settings.ready_key);
            add("AVIS_SHM_CHILD_COUNT", std::to_string(settings.count));
            add("AVIS_SHM_CHILD_SHARED_MEMORY", settings.shared_memory ? "1" : "0");
            add("AVIS_SHM_CHILD_SPARSE", settings.sparse ? "1" : "0");
            add("AVIS_SHM_CHILD_RESULT", settings.result.string());
            block.push_back(L'\0');

            std::wstring command =
                std::format(L"\"{}\" \"{}\" --out \"{}\"", executable, widen(child_test_name), log.wstring());
            STARTUPINFOW startup{ .cb = sizeof(STARTUPINFOW) };
            PROCESS_INFORMATION process{};
            if (CreateProcessW(
                    executable.c_str(),
                    command.data(),
                    nullptr,
                    nullptr,
                    FALSE,
                    CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                    block.data(),
                    nullptr,
                    &startup,
                    &process) == 0)
            {
                FAIL(std::format("CreateProcessW failed: {}", GetLastError()));
            }
            CloseHandle(process.hThread);
            process_ = process.hProcess;
        }

        ~child_process()
        {
            if (process_ != nullptr)
            {
                if (WaitForSingleObject(process_, 0) == WAIT_TIMEOUT)
                {
                    TerminateProcess(process_, 1);
                }
                CloseHandle(process_);
            }
        }

        child_process(const child_process&) = delete;
        child_process& operator=(const child_process&) = delete;

        // The exit code, or nullopt (and the child killed) after timeout
        std::optional<DWORD> wait(const std::chrono::milliseconds timeout)
        {
            if (WaitForSingleObject(process_, static_cast<DWORD>(timeout.count())) != WAIT_OBJECT_0)
            {
                TerminateProcess(process_, 1);
                return std::nullopt;
            }
            DWORD code = 0;
            GetExitCodeProcess(process_, &code);
            return code;
        }

    private:
        HANDLE process_ = nullptr;
    };

    child_result read_child_result(const std::filesystem::path& path)
    {
        child_result result;
        std::ifstream file{ path };
        REQUIRE(file.is_open());
        std::string line;
        while (std::getline(file, line))
        {
            std::istringstream fields{ line };
            std::string name;
            fields >> name;
            if (name == "received")
            {
                fields >> result.received;
            }
            else if (name == "intact")
            {
                fields >> result.intact;
            }
            else if (name == "shared")
            {
                fields >> result.shared;
            }
            else if (name == "cpu_ms")
            {
                fields >> result.cpu_milliseconds;
            }
            else if (name == "latency_us")
            {
                for (double value = 0; fields >> value;)
                {
                    result.latency_microseconds.push_back(value);
                }
            }
        }
        return result;
    }

    std::string read_text(const std::filesystem::path& path)
    {
        std::ifstream file{ path };
        return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    }

    // The parent's side of a child run: publishes `count` samples from `sending` once the child is subscribed
    struct child_run
    {
        child_result child;
        double put_microseconds = 0; // mean time in publisher::put
        double parent_cpu_milliseconds = 0; // the parent's CPU time while publishing
        int parent_shared = 0; // samples the parent allocated in shared memory
    };

    child_run run_child(
        session& sending,
        const std::string& endpoint,
        const publisher_options options,
        const bool child_shared_memory,
        const int count,
        const std::chrono::milliseconds period,
        const bool sparse)
    {
        static std::atomic<int> next_run{ 0 };
        const int run = next_run.fetch_add(1);
        const avis::tests::temporary_directory directory;

        child_settings settings;
        settings.connect = endpoint;
        settings.key = std::format("avis/test/shared_memory/child/{}/{}", GetCurrentProcessId(), run);
        settings.ready_key = settings.key + "/ready";
        settings.count = count;
        settings.shared_memory = child_shared_memory;
        settings.sparse = sparse;
        settings.result = directory.file("result.txt");

        publisher sender = value_of(sending.declare_publisher(settings.key, options));
        std::atomic<bool> ready{ false };
        auto watch = value_of(sending.watch_liveliness(
            settings.ready_key,
            [&](std::string_view, const avis::network::liveliness_event event)
            {
                if (event == avis::network::liveliness_event::appeared)
                {
                    ready = true;
                }
            }));

        child_process child{ settings, directory.file("child.log") };
        REQUIRE(avis::tests::wait_for([&] { return ready.load(); }, 30s));

        child_run outcome;
        double put_total = 0;
        const double cpu_before = process_cpu_milliseconds(GetCurrentProcess());
        for (int index = 0; index < count; ++index)
        {
            message_buffer buffer = allocate_sample(sending, sender, static_cast<std::uint64_t>(index) + 1);
            if (message_buffer_access::is_shared_memory(buffer))
            {
                ++outcome.parent_shared;
            }
            stamp(buffer);
            const auto before = std::chrono::steady_clock::now();
            REQUIRE(sender.put(std::move(buffer)).has_value());
            put_total += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - before).count();
            std::this_thread::sleep_for(period);
        }
        outcome.parent_cpu_milliseconds = process_cpu_milliseconds(GetCurrentProcess()) - cpu_before;
        outcome.put_microseconds = put_total / count;

        const auto code = child.wait(60s);
        INFO(read_text(directory.file("child.log")));
        REQUIRE(code.has_value());
        CHECK(*code == 0);
        outcome.child = read_child_result(settings.result);
        return outcome;
    }

    struct summary
    {
        double mean = 0;
        double median = 0;
        double p95 = 0;
        double max = 0;
    };

    summary summarise(std::vector<double> values)
    {
        if (values.empty())
        {
            return {};
        }
        std::ranges::sort(values);
        summary result;
        result.mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
        result.median = values[values.size() / 2];
        result.p95 = values[std::min(values.size() - 1, values.size() * 95 / 100)];
        result.max = values.back();
        return result;
    }
} // namespace

// Runs only in a child started by the cases below (its settings come from the environment)
TEST_CASE(child_test_name, "[.shared_memory_child]")
{
    const auto connect = environment("AVIS_SHM_CHILD_CONNECT");
    if (!connect)
    {
        SKIP("run by the shared-memory tests in a child process");
    }
    const std::string key = environment("AVIS_SHM_CHILD_KEY").value_or("");
    const std::string ready_key = environment("AVIS_SHM_CHILD_READY").value_or("");
    const int count = std::stoi(environment("AVIS_SHM_CHILD_COUNT").value_or("1"));
    const bool shared_memory = environment("AVIS_SHM_CHILD_SHARED_MEMORY").value_or("1") == "1";
    const bool sparse = environment("AVIS_SHM_CHILD_SPARSE").value_or("0") == "1";
    const std::filesystem::path result_path = environment("AVIS_SHM_CHILD_RESULT").value_or("");

    session_configuration configuration = avis::tests::loopback_configuration({}, { *connect });
    if (shared_memory)
    {
        // A receiver maps the sender's pool; its own is never used
        configuration = with_shared_memory(std::move(configuration), std::size_t{ 1 } << 20);
    }
    session receiving = avis::tests::open_session(configuration);

    std::mutex mutex;
    std::vector<double> latencies;
    std::atomic<int> received{ 0 };
    std::atomic<int> intact{ 0 };
    std::atomic<double> first_cpu{ 0 };
    std::atomic<double> last_cpu{ 0 };
    const std::uint64_t shared_before = shared_memory_statistics().received.load();

    subscriber listener = value_of(receiving.declare_subscriber(
        key,
        [&](const message_view sample)
        {
            const double latency = static_cast<double>(now_nanoseconds() - word_at(sample.payload(), 1)) / 1'000.0;
            const bool whole = is_intact(sample.payload(), sparse);
            const double cpu = process_cpu_milliseconds(GetCurrentProcess());
            {
                const std::scoped_lock lock{ mutex };
                latencies.push_back(latency);
            }
            if (whole)
            {
                ++intact;
            }
            if (received.fetch_add(1) == 0)
            {
                first_cpu = cpu;
            }
            last_cpu = cpu;
        }));
    // Declared after the subscriber, so it reaches the parent behind it
    auto ready = value_of(receiving.declare_liveliness(ready_key));

    avis::tests::wait_for([&] { return received.load() >= count; }, 30s);
    receiving.close(); // undeclares the subscriber after a running handler has finished

    std::ofstream file{ result_path };
    file << "received " << received.load() << '\n';
    file << "intact " << intact.load() << '\n';
    file << "shared " << (shared_memory_statistics().received.load() - shared_before) << '\n';
    file << "cpu_ms " << (last_cpu.load() - first_cpu.load()) << '\n';
    file << "latency_us";
    for (const double latency : latencies)
    {
        file << ' ' << latency;
    }
    file << '\n';
    REQUIRE(file.good());
}

TEST_CASE("a 6 MB shared-memory payload arrives intact in a second session in the same process", "[network]")
{
    require_shared_memory_feature();
    auto [sending, receiving] = avis::tests::connected_sessions(with_shared_memory(), with_shared_memory());

    reception got;
    subscriber listener = receive_into(receiving, "avis/test/shared_memory/local", got);
    avis::tests::wait_until_declarations_arrive(receiving, sending);

    publisher sender = value_of(
        sending.declare_publisher("avis/test/shared_memory/local", publisher_options{ .shared_memory = true }));
    const std::uint64_t shared_before = shared_memory_statistics().received.load();
    message_buffer buffer = allocate_sample(sending, sender, 42);
    CHECK(message_buffer_access::is_shared_memory(buffer));
    REQUIRE(sender.put(std::move(buffer)).has_value());

    REQUIRE(avis::tests::wait_for([&] { return got.received.load() == 1; }));
    CHECK(got.intact.load() == 1);
    // Mapped, not copied
    CHECK(shared_memory_statistics().received.load() - shared_before == 1);
}

TEST_CASE("a 6 MB shared-memory payload arrives intact in a child process", "[network]")
{
    require_shared_memory_feature();
    const std::string endpoint = avis::tests::free_loopback_endpoint();
    session sending = avis::tests::open_session(with_shared_memory(avis::tests::loopback_configuration({ endpoint })));

    const child_run run =
        run_child(sending, endpoint, publisher_options{ .shared_memory = true }, true, 3, 20ms, false);
    CHECK(run.parent_shared == 3);
    CHECK(run.child.received == 3);
    CHECK(run.child.intact == 3);
    CHECK(run.child.shared == 3);
}

TEST_CASE("a child process without shared memory receives a shared-memory payload as a copy", "[network]")
{
    require_shared_memory_feature();
    const std::string endpoint = avis::tests::free_loopback_endpoint();
    session sending = avis::tests::open_session(with_shared_memory(avis::tests::loopback_configuration({ endpoint })));

    const child_run run =
        run_child(sending, endpoint, publisher_options{ .shared_memory = true }, false, 2, 20ms, false);
    CHECK(run.parent_shared == 2);
    CHECK(run.child.received == 2);
    CHECK(run.child.intact == 2);
    CHECK(run.child.shared == 0);
}

TEST_CASE("a full shared-memory pool falls back to the heap without an error", "[network]")
{
    require_shared_memory_feature();
    // Room for one sample
    auto [sending, receiving] = avis::tests::connected_sessions(
        with_shared_memory({}, std::size_t{ 8 } << 20), with_shared_memory({}, std::size_t{ 1 } << 20));

    reception got;
    subscriber listener = receive_into(receiving, "avis/test/shared_memory/full", got);
    avis::tests::wait_until_declarations_arrive(receiving, sending);
    publisher sender =
        value_of(sending.declare_publisher("avis/test/shared_memory/full", publisher_options{ .shared_memory = true }));

    const std::uint64_t fell_back_before = shared_memory_statistics().fell_back.load();
    message_buffer first = allocate_sample(sending, sender, 1);
    message_buffer second = allocate_sample(sending, sender, 2);
    CHECK(message_buffer_access::is_shared_memory(first));
    CHECK_FALSE(message_buffer_access::is_shared_memory(second));
    CHECK(shared_memory_statistics().fell_back.load() - fell_back_before == 1);

    REQUIRE(sender.put(std::move(first)).has_value());
    REQUIRE(sender.put(std::move(second)).has_value());
    REQUIRE(avis::tests::wait_for([&] { return got.received.load() == 2; }));
    CHECK(got.intact.load() == 2);

    // Once the receiver has released it, the slot is reused
    CHECK(
        avis::tests::wait_for(
            [&]
            {
                const auto buffer = sending.allocate(sender, sample_size);
                return buffer && message_buffer_access::is_shared_memory(*buffer);
            }));
}

TEST_CASE("allocate uses the heap for a publisher without shared_memory and for an empty buffer", "[network]")
{
    require_shared_memory_feature();
    session sending = avis::tests::open_session(
        with_shared_memory(avis::tests::loopback_configuration({ avis::tests::free_loopback_endpoint() })));

    publisher plain = value_of(sending.declare_publisher("avis/test/shared_memory/plain"));
    const message_buffer heap = value_of(sending.allocate(plain, 1024));
    CHECK(heap.size() == 1024);
    CHECK_FALSE(message_buffer_access::is_shared_memory(heap));

    publisher shared = value_of(
        sending.declare_publisher("avis/test/shared_memory/shared", publisher_options{ .shared_memory = true }));
    CHECK(value_of(sending.allocate(shared, 0)).empty());
    CHECK(message_buffer_access::is_shared_memory(value_of(sending.allocate(shared, 1024))));
}

TEST_CASE("a shared-memory pool Zenoh can't create fails the open with shared_memory_unavailable", "[network]")
{
    require_shared_memory_feature();
    // Far beyond any machine's commit limit
    const auto opened = session::open(with_shared_memory(
        avis::tests::loopback_configuration({ avis::tests::free_loopback_endpoint() }), std::size_t{ 1 } << 50));
    REQUIRE_FALSE(opened.has_value());
    CAPTURE(opened.error().message);
    CHECK(avis::network::is_error(opened.error(), network_error_kind::shared_memory_unavailable));
}

// The spike's measurement: 100 samples of 6 MB, 50 ms apart, to a child process, over shared memory and over the heap
// path (both sessions without shared memory, as on the LAN but over loopback)
TEST_CASE("shared-memory spike measurement", "[.shared_memory_benchmark]")
{
    require_shared_memory_feature();
    constexpr int count = 100;

    struct mode
    {
        const char* name;
        bool shared_memory;
    };
    for (const mode current : { mode{ "shared memory", true }, mode{ "heap", false } })
    {
        const std::string endpoint = avis::tests::free_loopback_endpoint();
        session_configuration configuration = avis::tests::loopback_configuration({ endpoint });
        if (current.shared_memory)
        {
            configuration = with_shared_memory(std::move(configuration));
        }
        session sending = avis::tests::open_session(configuration);
        const child_run run = run_child(
            sending,
            endpoint,
            publisher_options{ .shared_memory = current.shared_memory },
            current.shared_memory,
            count,
            50ms,
            true);
        CHECK(run.child.received == count);
        CHECK(run.child.intact == count);

        const summary latency = summarise(run.child.latency_microseconds);
        WARN(
            std::format(
                "{}: {} of {} received ({} in shared memory, {} allocated in shared memory); latency mean {:.0f} us, "
                "median "
                "{:.0f} us, p95 {:.0f} us, max {:.0f} us; put {:.0f} us; CPU parent {:.0f} ms, child {:.0f} ms",
                current.name,
                run.child.received,
                count,
                run.child.shared,
                run.parent_shared,
                latency.mean,
                latency.median,
                latency.p95,
                latency.max,
                run.put_microseconds,
                run.parent_cpu_milliseconds,
                run.child.cpu_milliseconds));
    }
}
