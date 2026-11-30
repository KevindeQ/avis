#include "application/executable.h"

#include <cstddef>
#include <cstdio>
#include <format>
#include <iterator>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
// After Windows.h, which it needs
#include <Psapi.h>

namespace avis::application
{
    std::filesystem::path executable_directory()
    {
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0)
            {
                return std::filesystem::current_path();
            }
            if (length < path.size())
            {
                path.resize(length);
                return std::filesystem::path{ path }.parent_path();
            }
            path.resize(path.size() * 2);
        }
    }

    std::string computer_name()
    {
        wchar_t name[256]{};
        DWORD length = static_cast<DWORD>(std::size(name));
        if (!GetComputerNameExW(ComputerNameDnsHostname, name, &length))
        {
            return {};
        }
        return utf8(std::filesystem::path{ std::wstring_view{ name, length } });
    }

    std::string build_id()
    {
        const auto* const base = reinterpret_cast<const std::byte*>(GetModuleHandleW(nullptr));
        const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        return std::format("{:08x}{:x}", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    }

    process_memory current_process_memory()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        if (!K32GetProcessMemoryInfo(
                GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
        {
            return {};
        }
        return { .private_bytes = counters.PrivateUsage, .working_set_bytes = counters.WorkingSetSize };
    }

    std::string utf8(const std::filesystem::path& path)
    {
        const std::u8string text = path.generic_u8string();
        return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
    }

    void print_error(const std::string_view program, const std::string_view message)
    {
        std::fputs(std::format("{}: {}\n", program, message).c_str(), stderr);
        std::fflush(stderr);
    }
} // namespace avis::application
