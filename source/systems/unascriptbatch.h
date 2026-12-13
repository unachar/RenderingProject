#pragma once

#include "scripting/unacompiler.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Una
{
    // One update owns the snapshots. An editor save in the next update must never reuse stale code.
    class ScriptUpdateBatch
    {
      public:
        using WriteTimes = std::unordered_map<std::string, std::filesystem::file_time_type>;

        struct Source
        {
            std::string Code;
            uint64_t Hash = 0; // Zero also caches a failed read for this update.
        };

        struct Compilation
        {
            std::string Code;
            std::shared_ptr<CompiledProgram> Program;
            std::vector<Diagnostic> Diagnostics;
        };

        static uint64_t HashSource(const std::string& code)
        {
            uint64_t hash = 14695981039346656037ull;
            for (unsigned char byte : code)
            {
                hash ^= static_cast<uint64_t>(byte);
                hash *= 1099511628211ull;
            }
            return hash == 0 ? 1 : hash;
        }

        template <typename Reader> const Source* ReadOnce(const std::string& path, Reader read)
        {
            auto [it, inserted] = m_Sources.try_emplace(path);
            Source& source = it->second;
            if (inserted && read(path, source.Code))
                source.Hash = HashSource(source.Code);
            return source.Hash != 0 ? &source : nullptr;
        }

        const Source* FindLoaded(const std::string& path) const
        {
            const auto it = m_Sources.find(path);
            return it != m_Sources.end() && it->second.Hash != 0 ? &it->second : nullptr;
        }

        template <typename Probe, typename Reader>
        bool Poll(const std::string& path, WriteTimes& times, Probe probe, Reader read)
        {
            if (!m_Polled.insert(path).second)
                return false;
            std::error_code error;
            const auto stamp = probe(path, error);
            if (error)
                return false;
            auto [it, inserted] = times.try_emplace(path, stamp);
            if (inserted || it->second == stamp || !ReadOnce(path, read))
                return false;
            // A failed read (e.g. a temporarily locked file) is retried next poll.
            it->second = stamp;
            return true;
        }

        const Compilation& CompileOnce(const std::string& code, uint64_t hash)
        {
            auto [it, inserted] = m_Compilations.try_emplace(hash);
            Compilation& result = it->second;
            if (inserted || result.Code != code)
            {
                result.Code = code;
                result.Program = std::make_shared<CompiledProgram>();
                if (!Compiler::Compile(code, *result.Program, result.Diagnostics))
                    result.Program.reset();
            }
            return result;
        }

      private:
        std::unordered_set<std::string> m_Polled;
        std::unordered_map<std::string, Source> m_Sources;
        std::unordered_map<uint64_t, Compilation> m_Compilations;
    };
}
