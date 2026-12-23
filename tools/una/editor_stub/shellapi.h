#pragma once
// Process and shell calls of the Code Space (opening Visual Studio). They always fail outside Windows.
#include <windows.h>
#include <cwchar>

using INT_PTR = intptr_t;
using HINSTANCE = void*;
inline constexpr int TRUE = 1, FALSE = 0, MAX_PATH = 260, SW_SHOWNORMAL = 1;
inline constexpr DWORD HANDLE_FLAG_INHERIT = 1, STARTF_USESTDHANDLES = 0x100, CREATE_NO_WINDOW = 0x08000000;
struct SECURITY_ATTRIBUTES
{
    DWORD nLength;
    void* lpSecurityDescriptor;
    BOOL bInheritHandle;
};
struct STARTUPINFOW
{
    DWORD cb, dwFlags;
    HANDLE hStdInput, hStdOutput, hStdError;
};
struct PROCESS_INFORMATION
{
    HANDLE hProcess, hThread;
};
inline BOOL CreatePipe(HANDLE*, HANDLE*, SECURITY_ATTRIBUTES*, DWORD) { return FALSE; }
inline BOOL SetHandleInformation(HANDLE, DWORD, DWORD) { return FALSE; }
inline BOOL CreateProcessW(const wchar_t*, wchar_t*, void*, void*, BOOL, DWORD, void*, const wchar_t*, STARTUPINFOW*, PROCESS_INFORMATION*) { return FALSE; }
inline BOOL ReadFile(HANDLE, void*, DWORD, DWORD*, void*) { return FALSE; }
inline DWORD WaitForSingleObject(HANDLE, DWORD) { return 0; }
inline DWORD GetEnvironmentVariableW(const wchar_t*, wchar_t*, DWORD) { return 0; }
template <typename File> HINSTANCE ShellExecuteW(void*, const wchar_t*, File, const wchar_t*, const wchar_t*, int) { return nullptr; }
inline constexpr DWORD INVALID_FILE_ATTRIBUTES = 0xffffffff, ERROR_FILE_NOT_FOUND = ENOENT, ERROR_PATH_NOT_FOUND = ENOTDIR;
inline DWORD GetFileAttributesW(const char* path) { return access(path, F_OK) == 0 ? 0 : INVALID_FILE_ATTRIBUTES; }
inline constexpr int CSTR_EQUAL = 2;
template <typename Char> int CompareStringOrdinal(const Char* a, int, const Char* b, int, BOOL)
{
    return std::basic_string<Char>(a) == b ? CSTR_EQUAL : 1;
}
