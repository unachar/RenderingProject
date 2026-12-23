#pragma once
// The UNA test stub plus the few Win32 calls the material graph compiler makes.
#include "../../una/stub/pch.h"
#include <pthread.h>
#include <utility>

using SIZE_T = size_t;
using LPVOID = void*;
constexpr DWORD STACK_SIZE_PARAM_IS_A_RESERVATION = 0;
constexpr DWORD INFINITE = 0xffffffffu;

// Runs the entry to completion on a thread with the requested stack, so waiting has nothing left to do.
inline HANDLE CreateThread(void*, SIZE_T stack, DWORD (*entry)(LPVOID), void* parameter, DWORD, DWORD*)
{
    struct Start
    {
        DWORD (*Entry)(LPVOID);
        void* Parameter;
    } start{entry, parameter};
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack);
    pthread_t thread;
    const auto run = [](void* data) -> void* {
        auto* s = static_cast<Start*>(data);
        s->Entry(s->Parameter);
        return nullptr;
    };
    const bool started = pthread_create(&thread, &attributes, run, &start) == 0;
    pthread_attr_destroy(&attributes);
    if (!started)
    {
        return nullptr;
    }
    pthread_join(thread, nullptr);
    return reinterpret_cast<HANDLE>(intptr_t{-2}); // Not a file, so CloseHandle ignores it.
}
inline DWORD WaitForSingleObject(HANDLE, DWORD) { return 0; }
