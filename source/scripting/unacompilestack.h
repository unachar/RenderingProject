#pragma once

#include <windows.h>
#include <intrin.h>

namespace Una
{
    // Each synchronous compiler pass may run on a different sized thread stack.
    // Capture its bounds once and leave room for another frame and error reporting.
    class CompileStack
    {
      public:
        CompileStack()
        {
            GetCurrentThreadStackLimits(&m_Low, &m_High);
        }

        __declspec(noinline) bool HasRoom() const noexcept
        {
            constexpr ULONG_PTR reserve = 128 * 1024;
            const auto here = reinterpret_cast<ULONG_PTR>(_AddressOfReturnAddress());
            return here >= m_Low && here < m_High && here - m_Low >= reserve;
        }

      private:
        ULONG_PTR m_Low;
        ULONG_PTR m_High;
    };
}
