#pragma once
// The parts of ScriptSystem that the script editors use, with the real compiler, VM and Blueprint generator.
#include "componentmanager.h"
#include "scripting/scriptcomponent.h"
#include "scripting/unablueprint.h"
#include "scripting/unavm.h"
#include "../../../source/systems/unascriptbatch.h"
#include <fstream>
#include <sstream>

struct ScriptSystem
{
    static uint64_t ComputeSourceHash(const std::string& code) { return Una::ScriptUpdateBatch::HashSource(code); }
    static bool IsUnaBlueprintPath(const std::filesystem::path& path) { return Una::Blueprint::IsBlueprintPath(path); }
    static bool LoadSourceFromFile(const std::filesystem::path& path, std::string& source, std::string& error)
    {
        if (IsUnaBlueprintPath(path))
        {
            Una::Blueprint::Asset asset;
            if (!Una::Blueprint::LoadFromFile(path, asset, error)) return false;
            source = Una::Blueprint::GenerateSource(asset).Code;
            return true;
        }
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        source = text.str();
        return static_cast<bool>(file);
    }
    static bool SaveSourceToFile(const std::filesystem::path& path, const std::string& source, std::string&)
    {
        std::ofstream file(path);
        file << source;
        return static_cast<bool>(file);
    }
    static bool RunSelfTests(std::string& report) { report = "not available"; return false; }
    static bool EnsureCompiled(EntityID entity, ScriptComponent& script, bool force)
    {
        if (!script.Runtime) script.Runtime = std::make_shared<Una::ScriptRuntimeInstance>();
        auto& runtime = *script.Runtime;
        const uint64_t hash = ComputeSourceHash(script.SourceCode);
        if (force || runtime.CompiledSourceHash != hash)
        {
            auto program = std::make_shared<Una::CompiledProgram>();
            const bool ok = Una::Compiler::Compile(script.SourceCode, *program, runtime.CompileDiagnostics);
            runtime.CompiledSourceHash = hash;
            runtime.HasCompileError = !ok;
            if (ok) Una::VirtualMachine::InitializeInstance(runtime, program, entity, script.Properties);
        }
        return !runtime.HasCompileError;
    }
};
