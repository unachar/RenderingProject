#pragma once
#include "componentmanager.h"
#include "scripting/scriptcomponent.h"
#include <cstdio>
#include <filesystem>
#include <string>
struct EntitySnapshot {};
struct ImGuiManager
{
    inline static bool m_ShowUnaBlueprintWindow = true;
    inline static EntityID s_Selected = g_kINVALID_ENTITY;
    template <typename... Args> static void AddLog(const char* format, Args... args)
    {
        if constexpr (sizeof...(args) == 0) std::printf("log: %s\n", format);
        else std::printf("log: "), std::printf(format, args...), std::printf("\n");
    }
    static EntityID GetSelectedEntity() { return s_Selected; }
    static const char* GetEntityDisplayName(EntityID entity)
    {
        static std::string name;
        name = "Entity #" + std::to_string(entity);
        return name.c_str();
    }
    static std::string MakeRelativeAssetPath(const std::filesystem::path& path) { return path.generic_string(); }
    static void RequestQuit() {}
    template <typename... Args> static void BeginUndoCapture(Args&&...) {}
    static EntitySnapshot CaptureEntity(EntityID) { return {}; }
};
