#include "driver_host/fault_firewall.h"

#include "application/executable.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <string_view>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace avis::driver_host::detail
{
    namespace
    {
        std::string_view name_of(const std::uint32_t code) noexcept
        {
            switch (code)
            {
            case EXCEPTION_ACCESS_VIOLATION:
                return "access violation";
            case EXCEPTION_IN_PAGE_ERROR:
                return "in-page error";
            case EXCEPTION_INT_DIVIDE_BY_ZERO:
                return "integer division by zero";
            case EXCEPTION_INT_OVERFLOW:
                return "integer overflow";
            case EXCEPTION_FLT_DIVIDE_BY_ZERO:
                return "floating-point division by zero";
            case EXCEPTION_ILLEGAL_INSTRUCTION:
                return "illegal instruction";
            case EXCEPTION_DATATYPE_MISALIGNMENT:
                return "misaligned access";
            case EXCEPTION_BREAKPOINT:
                return "breakpoint";
            default:
                return "structured exception";
            }
        }

        std::string_view verb_of(const std::uint64_t access) noexcept
        {
            switch (access)
            {
            case 0:
                return "reading";
            case 1:
                return "writing";
            default:
                return "executing";
            }
        }

        // "avis_driver_host.exe+0x1a2b", which holds wherever the module is loaded
        std::string place_of(const void* const address)
        {
            HMODULE module = nullptr;
            std::array<wchar_t, 1024> path{};
            if (GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<const wchar_t*>(address),
                    &module) == 0 ||
                GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())) == 0)
            {
                return std::format("{}", address);
            }
            const auto offset = static_cast<const std::byte*>(address) - reinterpret_cast<const std::byte*>(module);
            return std::format("{}+{:#x}", application::utf8(std::filesystem::path{ path.data() }.filename()), offset);
        }
    } // namespace

    std::string describe(const structured_exception& exception)
    {
        std::string text = std::format("{} (0x{:08X})", name_of(exception.code), exception.code);
        if (exception.has_access)
        {
            text += std::format(" {} {:#x}", verb_of(exception.access), exception.target);
        }
        return text + " at " + place_of(exception.address);
    }
} // namespace avis::driver_host::detail
