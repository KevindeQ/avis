#include "application/executable.h"

#include <cstdio>
#include <format>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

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
