// What the headless applications' processes share (apps/shared/application/): the crash handler's minidump and the stop
// signal. Their command line and configuration are tested through the World's and the Driver Host's.

#include "application/crash_handler.h"
#include "application/executable.h"
#include "application/stop_signal.h"
#include "helpers/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

using namespace avis::application;

TEST_CASE("the crash handler's minidump is written to the log directory", "[application][unit]")
{
    const avis::tests::temporary_directory directory;
    const std::filesystem::path logs = directory.file("logs");
    const auto dump = write_minidump(logs, "application-test");
    REQUIRE(dump);
    CHECK(dump->parent_path() == logs);
    CHECK(dump->filename().string().starts_with("application-test_"));
    CHECK(dump->extension() == ".dmp");
    // A minidump starts with its signature
    std::string signature(4, ' ');
    std::ifstream file{ *dump, std::ios::binary };
    REQUIRE(file.read(signature.data(), 4));
    CHECK(signature == "MDMP");
}

TEST_CASE("another process stops an application through its named event", "[application][unit]")
{
    auto signal = stop_signal::install("avis_application_test");
    REQUIRE(signal);
    const HANDLE event = OpenEventW(
        EVENT_MODIFY_STATE, FALSE, std::format(L"Local\\avis_application_test_stop_{}", GetCurrentProcessId()).c_str());
    REQUIRE(event != nullptr);
    std::thread launcher{ [event] { SetEvent(event); } };
    signal->wait();
    launcher.join();
    CloseHandle(event);
}

TEST_CASE("the machine has a name and the binary an id", "[application][unit]")
{
    CHECK_FALSE(avis::application::computer_name().empty());
    const std::string id = avis::application::build_id();
    CHECK(id.size() > 8);
    CHECK(id.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(avis::application::build_id() == id);
}

TEST_CASE("the executable's directory is the tests'", "[application][unit]")
{
    CHECK(std::filesystem::exists(executable_directory() / "avis_tests.exe"));
    CHECK(utf8(std::filesystem::path{ L"C:\\\u00e9t\u00e9\\a" }) == "C:/\xc3\xa9t\xc3\xa9/a");
}
