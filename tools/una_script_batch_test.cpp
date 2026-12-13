// From a VS x64 developer prompt, compile with the UNA language-server include directories,
// source/scripting/{unaapi,unalexer,unacompiler}.cpp and /std:c++20 /EHsc /utf-8.
#include "../source/systems/unascriptbatch.h"
#include <iostream>

int main()
{
    using namespace Una;
    ScriptUpdateBatch::WriteTimes stamps;
    int checks = 0, reads = 0;
    auto time = std::filesystem::file_time_type{};
    const std::string path = "same.unabp";
    std::string code = "int Health = 10; void OnStart() { Health = 5; }";
    auto probe = [&](const std::string&, std::error_code&) { ++checks; return time; };
    bool readable = true;
    auto read = [&](const std::string&, std::string& text) { ++reads; text = code; return readable; };
    ScriptUpdateBatch startup;
    std::shared_ptr<CompiledProgram> firstProgram;
    for (int i = 0; i < 1000; ++i)
    {
        if (startup.Poll(path, stamps, probe, read))
            return 1; // first sight is not a change
        const auto* file = startup.ReadOnce(path, read);
        if (!file || file->Code != code)
            return 2;
        const auto& result = startup.CompileOnce(file->Code, file->Hash);
        if (!result.Program || !result.Diagnostics.empty() || (firstProgram && firstProgram != result.Program))
            return 3;
        firstProgram = result.Program;
    }
    if (checks != 1 || reads != 1)
        return 4;

    ScriptUpdateBatch unchanged;
    if (unchanged.Poll(path, stamps, probe, read) || checks != 2 || reads != 1)
        return 5;

    time += std::chrono::seconds(1);
    readable = false;
    ScriptUpdateBatch busy;
    for (int i = 0; i < 1000; ++i)
        if (busy.Poll(path, stamps, probe, read) || busy.ReadOnce(path, read))
            return 6;
    if (checks != 3 || reads != 2)
        return 7;

    readable = true;
    code = "int Health = 4;";
    ScriptUpdateBatch changed;
    if (!changed.Poll(path, stamps, probe, read) || changed.Poll(path, stamps, probe, read))
        return 8;
    const auto* file = changed.FindLoaded(path);
    if (!file || file->Code != code || checks != 4 || reads != 3)
        return 9;
    if (changed.CompileOnce(code, file->Hash).Program == firstProgram)
        return 10;
    // Hashes are hints, not identity: never execute unrelated code on a collision.
    const auto& broken = changed.CompileOnce("void OnStart( {", file->Hash);
    if (broken.Program || broken.Diagnostics.empty())
        return 11;
    if (!changed.CompileOnce(code, file->Hash).Program)
        return 12;
    std::cout << "PASS: 1000 shared users, initial read, unchanged poll, retry, reload, compiler diagnostics\n";
    return 0;
}
