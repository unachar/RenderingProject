#pragma once
// Just enough of Win32 for the UNA compiler and VM to run in a Linux test process.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

using ULONG_PTR = uintptr_t;
using DWORD = uint32_t;
struct POINT
{
    long x = 0, y = 0;
};
#define __declspec(x) __attribute__((x))
#define _AddressOfReturnAddress() __builtin_frame_address(0)

inline void GetCurrentThreadStackLimits(ULONG_PTR* low, ULONG_PTR* high)
{
    pthread_attr_t attributes;
    void* stack = nullptr;
    size_t size = 0;
    pthread_getattr_np(pthread_self(), &attributes);
    pthread_attr_getstack(&attributes, &stack, &size);
    pthread_attr_destroy(&attributes);
    *low = reinterpret_cast<ULONG_PTR>(stack);
    *high = *low + size;
}

inline DWORD GetEnvironmentVariableA(const char*, char*, DWORD)
{
    return 0;
}

// File replacement as used by atomic saves. Paths are narrow because std::filesystem::path is narrow here.
using HANDLE = void*;
using BOOL = int;
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(intptr_t{-1}))
inline int FileOf(HANDLE file) { return static_cast<int>(reinterpret_cast<intptr_t>(file)); }
enum : DWORD
{
    GENERIC_WRITE = 1, CREATE_NEW = 1, FILE_ATTRIBUTE_NORMAL = 0, ERROR_FILE_EXISTS = 80, ERROR_ALREADY_EXISTS = 183,
    MOVEFILE_REPLACE_EXISTING = 1, MOVEFILE_WRITE_THROUGH = 8,
};
inline DWORD GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }
inline DWORD GetLastError() { return errno == EEXIST ? ERROR_FILE_EXISTS : static_cast<DWORD>(errno); }
inline HANDLE CreateFileW(const char* path, DWORD, DWORD, void*, DWORD, DWORD, void*)
{
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(open(path, O_WRONLY | O_CREAT | O_EXCL, 0644)));
}
inline BOOL WriteFile(HANDLE file, const void* data, DWORD size, DWORD* written, void*)
{
    const ssize_t count = write(FileOf(file), data, size);
    *written = count < 0 ? 0 : static_cast<DWORD>(count);
    return count >= 0;
}
inline BOOL FlushFileBuffers(HANDLE file) { return fsync(FileOf(file)) == 0; }
inline BOOL CloseHandle(HANDLE file) { return close(FileOf(file)) == 0; }
inline BOOL DeleteFileW(const char* path) { return unlink(path) == 0; }
inline BOOL MoveFileExW(const char* from, const char* to, DWORD) { return rename(from, to) == 0; }

enum : int
{
    VK_LBUTTON = 0x01, VK_RBUTTON = 0x02, VK_MBUTTON = 0x04, VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0D,
    VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12, VK_ESCAPE = 0x1B, VK_SPACE = 0x20, VK_PRIOR = 0x21,
    VK_NEXT = 0x22, VK_END = 0x23, VK_HOME = 0x24, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28,
    VK_INSERT = 0x2D, VK_DELETE = 0x2E, VK_F1 = 0x70, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10,
    VK_F11, VK_F12, VK_LSHIFT = 0xA0, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU,
};
