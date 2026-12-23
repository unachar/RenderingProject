#pragma once
#include <filesystem>
#include <string>
namespace ProceduralIO
{
    inline std::filesystem::path s_Chosen; // What the "dialog" returns next; empty cancels it.
    inline bool OpenFileDialog(const wchar_t*, std::filesystem::path& path) { path = s_Chosen; return !path.empty(); }
    inline bool SaveFileDialog(const wchar_t*, const wchar_t*, const std::wstring&, std::filesystem::path& path)
    {
        path = s_Chosen;
        return !path.empty();
    }
}
