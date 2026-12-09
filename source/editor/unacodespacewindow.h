#pragma once

#include "ecs.h"
#include <filesystem>

class UnaCodeSpaceWindow
{
  public:
    static void OpenForEntity(EntityID entity);
    static void OpenFile(const std::filesystem::path& path);
    static void Draw(bool* open);
    static bool HasFocus();
    static void Shutdown();
};
