#ifndef AVIS_SHARED_APPLICATION_EXECUTABLE_H
#define AVIS_SHARED_APPLICATION_EXECUTABLE_H

// Where and what the process's executable is, and paths and messages for a console application's main

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace avis::application
{
    // The directory of the running executable, or the current directory when Windows can't tell
    std::filesystem::path executable_directory();

    // The machine's name, for describe (02 §5.2, §5.3); empty when Windows can't tell
    std::string computer_name();

    // Identifies the running binary (02 §5.3): the PE header's time stamp and image size in hexadecimal, as symbol
    // servers name binaries. Another link gives another id. The version isn't in it: describe has it apart.
    std::string build_id();

    struct process_memory
    {
        std::uint64_t private_bytes = 0; // committed, the process's own
        std::uint64_t working_set_bytes = 0; // resident
    };

    // This process's now; zeros when Windows can't tell
    process_memory current_process_memory();

    // `path` in UTF-8 with forward slashes, for messages
    std::string utf8(const std::filesystem::path& path);

    // "<program>: <message>" on stderr, for what fails before there's a log
    void print_error(std::string_view program, std::string_view message);
} // namespace avis::application

#endif
