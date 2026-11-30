// The firewall's thunk, on its own: a function with __try can't have objects with destructors, and nothing of the calls
// it guards may be inlined into it.

#include "driver_host/fault_firewall.h"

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
        constexpr DWORD cpp_exception = 0xE06D7363; // MSVC's C++ exceptions
        constexpr DWORD heap_corruption = 0xC0000374; // STATUS_HEAP_CORRUPTION

        int filter(const EXCEPTION_POINTERS* const exception, structured_exception& seen) noexcept
        {
            const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
            switch (record.ExceptionCode)
            {
            case EXCEPTION_STACK_OVERFLOW: // the thread has no guard page left
            case heap_corruption:
            case cpp_exception: // none comes here
                return EXCEPTION_CONTINUE_SEARCH;
            default:
                break;
            }
            seen.code = record.ExceptionCode;
            seen.address = record.ExceptionAddress;
            if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
            {
                seen.has_access = true;
                seen.access = record.ExceptionInformation[0];
                seen.target = record.ExceptionInformation[1];
            }
            return EXCEPTION_EXECUTE_HANDLER;
        }
    } // namespace

    bool call_structured(void (*const call)(void*), void* const argument, structured_exception& seen)
    {
        __try
        {
            call(argument);
        }
        __except (filter(GetExceptionInformation(), seen))
        {
            return false;
        }
        return true;
    }
} // namespace avis::driver_host::detail
