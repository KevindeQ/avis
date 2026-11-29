#ifndef AVIS_SHARED_APPLICATION_EXECUTABLE_H
#define AVIS_SHARED_APPLICATION_EXECUTABLE_H

// Where and what the process's executable is, and paths and messages for a console application's main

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

    // `path` in UTF-8 with forward slashes, for messages
    std::string utf8(const std::filesystem::path& path);

    // "<program>: <message>" on stderr, for what fails before there's a log
    void print_error(std::string_view program, std::string_view message);
} // namespace avis::application

#endif
