#ifndef AVIS_SHARED_APPLICATION_CRASH_HANDLER_H
#define AVIS_SHARED_APPLICATION_CRASH_HANDLER_H

// A headless application's last word on a crash (docs/design/05-world.md §11, 05a §8): an unhandled structured
// exception, or an uncaught C++ exception that reaches std::terminate, writes a minidump to the log directory before
// the process dies. The Workbench then sees the process's liveliness go and pauses. Windows types stay in the .cpp.

#include "avis/error.h"

#include <filesystem>
#include <string_view>

namespace avis::application
{
    // Installs the process's unhandled-exception filter and std::terminate handler, which write
    // "<directory>/<prefix>_<yyyymmdd>_<hhmmss>_<pid>.dmp" and print its path on stderr, after `program`. The process
    // then ends with the exception's code (the filter) or through std::abort (terminate). `directory` is created when
    // the dump is written. Call once, from main, before starting threads; a later call replaces what it's given.
    void install_crash_handler(
        std::string_view program, const std::filesystem::path& directory, std::string_view prefix);

    // Writes a minidump of the current process: its threads, stacks, data segments and handles. `exception_pointers`
    // is the filter's EXCEPTION_POINTERS*, or null for a dump without an exception record. Returns the file's path; an
    // error is error_domain::io. Safe on any thread, while the process still runs normally.
    result<std::filesystem::path> write_minidump(
        const std::filesystem::path& directory, std::string_view prefix, void* exception_pointers = nullptr);
} // namespace avis::application

#endif
