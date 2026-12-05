// A stand-in for the World and the Driver Host that the Workbench starts locally (docs/tasks/12-workbench.md §12.27):
// with --world-id it runs the fake World, with --host-id the fake host, each declaring its liveliness token and
// answering describe and connect, until it's killed. --configuration names a file whose lines are the Zenoh endpoints
// to connect to (the test's Workbench). It writes a line to stdout and one to stderr once it's up.

#include "helpers/fake_host.h"
#include "helpers/fake_world.h"

#include "avis/network/session.h"
#include "avis/runtime.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

int wmain(const int count, wchar_t** const arguments)
{
    std::optional<std::string> world_id;
    std::optional<std::string> host_id;
    std::wstring configuration;
    const auto narrow = [](const std::wstring& text) { return std::string(text.begin(), text.end()); };
    for (int index = 1; index + 1 < count; index += 2)
    {
        const std::wstring option = arguments[index];
        const std::wstring value = arguments[index + 1];
        if (option == L"--world-id")
        {
            world_id = narrow(value);
        }
        else if (option == L"--host-id")
        {
            host_id = narrow(value);
        }
        else if (option == L"--configuration")
        {
            configuration = value;
        }
    }
    if (world_id.has_value() == host_id.has_value())
    {
        std::fputs(
            "usage: avis_local_process_fake (--world-id <id> | --host-id <id>) [--configuration <file>]\n", stderr);
        return 2;
    }

    avis::runtime_configuration runtime_settings;
    runtime_settings.io.threads = 1;
    runtime_settings.parallel.workers = 1;
    runtime_settings.application_threads = 1;
    runtime_settings.logging.console = false;
    runtime_settings.logging.debugger_output = false;
    runtime_settings.logging.file.reset();
    avis::runtime runtime{ runtime_settings };

    avis::network::session_configuration network;
    network.scouting.multicast_enabled = false;
    if (!configuration.empty())
    {
        std::ifstream file{ configuration };
        for (std::string line; std::getline(file, line);)
        {
            if (!line.empty())
            {
                network.connect.push_back(line);
            }
        }
    }
    auto session = avis::network::session::open(network);
    if (!session)
    {
        std::fprintf(stderr, "the session didn't open: %s\n", session.error().message.c_str());
        return 3;
    }

    std::optional<avis::tests::fake_world> world;
    std::optional<avis::tests::fake_host> host;
    if (world_id)
    {
        avis::tests::fake_world_options options{ .world_id = *world_id };
        options.catalogue.world_version = "fake";
        world.emplace(*session, std::move(options));
    }
    else
    {
        avis::tests::fake_host_options options{ .host_id = *host_id };
        options.catalogue.host_version = "fake";
        options.catalogue.build_id = "fake-build";
        host.emplace(*session, std::move(options));
    }
    std::printf("fake %s %s is up\n", world_id ? "world" : "host", (world_id ? *world_id : *host_id).c_str());
    std::fflush(stdout);
    std::fputs("a line on stderr\n", stderr);
    std::fflush(stderr);
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::seconds{ 1 });
    }
}
