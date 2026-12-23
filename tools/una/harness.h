#pragma once
// Compile and run UNA source in a test process.
#include "pch.h"
#include "scripting/unacompiler.h"
#include "scripting/unavm.h"
#include "world.h"
#include <cstdio>
#include <string>

namespace UnaTest
{
    inline int g_Checks = 0;
    inline int g_Failures = 0;

    inline void Check(bool ok, const std::string& what)
    {
        ++g_Checks;
        if (!ok)
        {
            ++g_Failures;
            std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        }
    }

    struct Script
    {
        std::shared_ptr<Una::CompiledProgram> Program = std::make_shared<Una::CompiledProgram>();
        std::vector<Una::Diagnostic> Diagnostics;
        Una::ScriptRuntimeInstance Runtime;
        EntityID Self = 0;
        bool Compiled = false;

        explicit Script(const std::string& source)
        {
            Self = World::CreateEntity().GetID();
            ComponentManager::AddComponent(Self, ComponentType::TRANSFORM);
            Compiled = Una::Compiler::Compile(source, *Program, Diagnostics);
            if (Compiled)
            {
                Una::VirtualMachine::InitializeInstance(Runtime, Program, Self, {});
            }
        }
        ~Script() { World::DestroyEntity(Entity(Self)); }

        // The formatted return value, or "!message" for a compile or runtime error.
        std::string Call(const std::string& function, const std::vector<Una::Value>& args = {})
        {
            if (!Compiled)
            {
                return "!" + FirstError();
            }
            if (Runtime.HasRuntimeError)
            {
                return "!" + Runtime.RuntimeErrorMessage;
            }
            Una::Value result;
            const int index = Program->FindFunction(function);
            if (index < 0)
            {
                return "!no function";
            }
            if (!Una::VirtualMachine::ExecuteFunction(Runtime, Self, index, args.data(), args.size(), &result))
            {
                return "!" + Runtime.RuntimeErrorMessage;
            }
            return Una::VirtualMachine::FormatValueToString(Runtime, result);
        }

        std::string FirstError() const
        {
            for (const auto& d : Diagnostics)
            {
                if (!d.IsWarning)
                {
                    return std::to_string(d.Line) + ":" + std::to_string(d.Column) + " " + d.Message;
                }
            }
            return {};
        }
        bool HasWarning(const std::string& part) const
        {
            for (const auto& d : Diagnostics)
            {
                if (d.IsWarning && d.Message.find(part) != std::string::npos)
                {
                    return true;
                }
            }
            return false;
        }
    };

    // Body of a function returning the given type.
    inline std::string Eval(const std::string& type, const std::string& body, const std::string& globals = {})
    {
        return Script(globals + "\n" + type + " F() {\n" + body + "\n}\n").Call("F");
    }

    inline void Expect(const std::string& type, const std::string& body, const std::string& expected,
                       const std::string& globals = {})
    {
        const auto actual = Eval(type, body, globals);
        Check(actual == expected, body + "\n   expected: " + expected + "\n   actual:   " + actual);
    }
    // A compile or runtime error that mentions `part`.
    inline void ExpectError(const std::string& type, const std::string& body, const std::string& part,
                            const std::string& globals = {})
    {
        const auto actual = Eval(type, body, globals);
        Check(actual.starts_with("!") && actual.find(part) != std::string::npos,
              body + "\n   expected error: " + part + "\n   actual:         " + actual);
    }
}
