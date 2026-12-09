#pragma once

#include "unatypes.h"
#include "unaapi.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Una
{
    struct ScriptRuntimeInstance;
}

struct ScriptComponentSettings
{
    bool Enabled = true;
    std::string AssetPath;
    bool SyncWithAsset = false;
    std::string SourceCode = Una::ApiCatalog::MakeDefaultScriptCode();
    std::vector<Una::SerializedPropertyValue> Properties;
    uint64_t Revision = 1;
};

struct ScriptComponent : ScriptComponentSettings
{
    std::shared_ptr<Una::ScriptRuntimeInstance> Runtime;

    ScriptComponent() = default;

    ScriptComponent(const ScriptComponent& other) : ScriptComponentSettings(other) {}

    ScriptComponent& operator=(const ScriptComponent& other)
    {
        if (this != &other)
        {
            ScriptComponentSettings::operator=(other);
            Runtime.reset();
        }
        return *this;
    }

    ScriptComponent(ScriptComponent&&) noexcept = default;
    ScriptComponent& operator=(ScriptComponent&&) noexcept = default;
};
