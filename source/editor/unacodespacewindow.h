#pragma once

#include "ecs.h"
#include <filesystem>

class UnaCodeSpaceWindow
{
  public:
    static void OpenForEntity(EntityID entity);
    static void OpenFile(const std::filesystem::path& path);
    // Visual Studio 2026 で .una を開く。VS が見つからない・起動できないときは false
    static bool OpenInVisualStudio(const std::filesystem::path& path);
    static void Draw(bool* open);
    static bool HasFocus();
    static void Shutdown();
};
