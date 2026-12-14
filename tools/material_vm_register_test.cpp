// Standalone x64 /O2 /std:c++20 /EHsc /utf-8: link the same sources as
// material_layer_test.cpp. The new counter includes the compiler's worker thread.
#include "../source/assets/materialgraphcompiler.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>

using Kind = MaterialNodeKind;
using Pin = MaterialOutputPin;
namespace Vm = MaterialGraphVm;

static std::atomic<bool> tracking = false;
static std::atomic<size_t> calls, bytes;

void* operator new(size_t size)
{
    if (tracking.load(std::memory_order_relaxed))
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        bytes.fetch_add(size, std::memory_order_relaxed);
    }
    if (auto* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

static void Check(bool ok, const std::string& message)
{
    if (!ok)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

struct Fixture
{
    MaterialGraph graph;
    uint64_t output = graph.AddNode(Kind::Output, 0, 0);

    void Connect(uint64_t from, uint64_t to, size_t pin)
    {
        std::string error;
        Check(graph.Connect(graph.FindNode(from)->OutputPin, graph.FindNode(to)->InputPins.at(pin), error), error);
    }

    uint64_t Add(Kind kind, uint64_t a = 0, uint64_t b = 0)
    {
        auto id = graph.AddNode(kind, 0, 0);
        if (a)
            Connect(a, id, 0);
        if (b)
            Connect(b, id, 1);
        return id;
    }
};

static void Equal(const Vm::Program& a, const Vm::Program& b)
{
    Check(a.Success == b.Success && a.Error == b.Error && a.Texels == b.Texels &&
          a.InstructionDims == b.InstructionDims && a.Instructions == b.Instructions && a.Registers == b.Registers &&
          a.Hash == b.Hash && a.UsesTime == b.UsesTime && a.UsesView == b.UsesView && a.TargetDims == b.TargetDims &&
          a.WorldSolidSpace == b.WorldSolidSpace && a.NeedsLocalPos == b.NeedsLocalPos &&
          a.NeedsObjectScale == b.NeedsObjectScale && a.NeedsSolidNormal == b.NeedsSolidNormal,
          "Program metadata, bytecode or register placement changed");
}

struct Cost
{
    size_t Calls;
    size_t Bytes;
};

static Cost Measure(const char* label, const MaterialGraph& graph, const Vm::Program& reference,
                    Vm::Options options = {})
{
    options.AlreadyValidated = true;
    calls = bytes = 0;
    tracking = true;
    auto program = Vm::Compile(graph, {}, options);
    tracking = false;
    Equal(reference, program);

    using Clock = std::chrono::steady_clock;
    std::array<double, 21> times;
    for (auto& time : times)
    {
        const auto start = Clock::now();
        auto sample = Vm::Compile(graph, {}, options);
        time = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        Equal(reference, sample);
    }
    std::sort(times.begin(), times.end());
    std::cout << label << ": " << reference.Instructions << " ops, " << reference.Registers << " registers, "
              << reference.Hash << " hash, " << calls.load() << " allocations, " << bytes.load()
              << " bytes, median " << times[times.size() / 2] << " us\n";
    return {calls.load(), bytes.load()};
}

static void CheckSparsePreview()
{
    Fixture f;
    const auto source = f.Add(Kind::Time);
    const auto target = f.Add(Kind::Abs, source);
    constexpr uint64_t sparseId = (1ull << 53) - 1;
    f.graph.FindNode(target)->Id = sparseId;
    Vm::Options preview;
    preview.TargetNode = sparseId;
    const auto reference = Vm::Compile(f.graph, {}, preview);
    Check(reference.Success && reference.Instructions == 2, "Missing sparse preview: " + reference.Error);
    const auto small = Measure("Tiny preview", f.graph, reference, preview);
    for (int i = 0; i < 1024; ++i)
        f.Add(Kind::Constant);
    std::reverse(f.graph.Nodes.begin(), f.graph.Nodes.end());
    Equal(reference, Vm::Compile(f.graph, {}, preview));
    const auto large = Measure("Same preview with 1024 unused nodes", f.graph, reference, preview);
    Check(large.Bytes <= small.Bytes + 512, "Preview scratch scales with disconnected nodes");

    // Bypass validation only to exercise the VM's own guard for re-entry during lowering.
    f.graph.Links.front().SourcePin = f.graph.FindNode(sparseId)->OutputPin;
    preview.AlreadyValidated = true;
    const auto cyclic = Vm::Compile(f.graph, {}, preview);
    Check(!cyclic.Success && cyclic.Error.find("循環") != std::string::npos && cyclic.Texels.empty(),
          "Recursive visit was mistaken for a completed expression");
}

static void CheckOperandPacking()
{
    Fixture f;
    const auto a = f.Add(Kind::FractalNoise);
    const auto b = f.Add(Kind::ProceduralNoise);
    f.graph.FindNode(a)->Value = {2, 1, 0x123456, 1};
    f.graph.FindNode(b)->Value = {3, 0x654321, 0, 0};
    const auto mix = f.Add(Kind::Lerp, a, b);
    f.Connect(a, mix, 2);
    f.Connect(mix, f.output, static_cast<size_t>(Pin::Roughness));
    const auto original = Vm::Compile(f.graph, {});
    Check(original.Success, original.Error);

    // Each noise op spans 11 arguments and 5 immediates. Check both edges of each range, including padding.
    using Texel = std::array<float, 4>;
    const Texel seeds[] = {{2, 1, 0x3456, 0x12}, {3, 6, 0x4321, 0x65}};
    size_t found = 0, firstTile = 0;
    const auto& code = original.Texels;
    for (size_t i = Vm::kHeaderTexels; i < code.size();)
    {
        const auto& op = code[i];
        Check(op[2] >= 1 && op[2] <= static_cast<float>(code.size() - i), "Bad instruction length");
        if (op[0] == 28) // OpNoise
        {
            Check(found < 2 && op[2] == 6 && op[3] == 3, "Invalid noise operand counts");
            Check(code[i + 1][0] >= 0 && code[i + 3][2] >= 0 && code[i + 3][3] == -1, "Truncated noise inputs");
            Check(code[i + 4] == seeds[found] && code[i + 5] == Texel{found == 0 ? 1.0f : 0.0f, 0, 0, 0},
                  "Noise immediates crossed an instruction boundary");
            if (found == 0)
                firstTile = i + 5;
            ++found;
        }
        i += static_cast<size_t>(op[2]);
    }
    Check(found == 2, "Missing noise instructions");
    f.graph.FindNode(a)->Value[3] = 0;
    auto expected = code;
    expected[firstTile][0] = 0;
    const auto edited = Vm::Compile(f.graph, {});
    Check(edited.Success && edited.Texels == expected && edited.Hash != original.Hash, "Stale tile after edit");
    f.graph.FindNode(a)->Value[3] = 1;
    Equal(original, Vm::Compile(f.graph, {}));
}

static void CheckPressure(int count)
{
    Fixture f;
    auto current = f.Add(Kind::Time);
    for (int i = 1; i < count; ++i)
    {
        const auto parameter = f.Add(Kind::ScalarParameter);
        f.graph.FindNode(parameter)->Value[0] = static_cast<float>(i);
        current = f.Add(Kind::Add, parameter, current);
    }
    f.Connect(current, f.output, static_cast<size_t>(Pin::Metallic));
    const auto result = Vm::Compile(f.graph, {});
    if (count <= Vm::kMaxRegisters)
        Check(result.Success && result.Registers == count, "Last valid register rejected: " + result.Error);
    else
        Check(!result.Success && result.Error.find(std::to_string(count)) != std::string::npos,
              "Missing overflow error for first invalid register");
}

int main()
{
    CheckSparsePreview();
    CheckOperandPacking();
    CheckPressure(Vm::kMaxRegisters);
    CheckPressure(Vm::kMaxRegisters + 1);
    Fixture f;
    const auto t = f.Add(Kind::Time);
    f.Connect(t, f.output, static_cast<size_t>(Pin::Metallic)); // output must stay live
    auto current = t;
    for (int i = 0; i < 96; ++i)
        current = f.Add(Kind::Abs, current);
    const auto doubled = f.Add(Kind::Add, current, current); // repeated last-use argument
    current = f.Add(Kind::Multiply, doubled, f.Add(Kind::CameraDistance));
    f.Connect(current, f.output, static_cast<size_t>(Pin::Roughness));
    auto full = Vm::Compile(f.graph, {});
    Check(full.Success && full.Registers == 3 && full.UsesTime && full.UsesView, "Register reuse: " + full.Error);
    // Frozen FNV hashes cover the register layout and exact encoded instructions (excluding header 0).
    Check(full.Hash == 188185812181189774ull, "VM layout changed for pinned/repeated inputs");
    Check(full.Texels[1][1] == 0 && full.Texels[1][2] != full.Texels[1][1], "Pinned output overwritten");
    MaterialGraph copy;
    std::string error;
    Check(MaterialGraph::Deserialize(f.graph.Serialize(), copy, error), error);
    Equal(full, Vm::Compile(copy, {}));
    auto cost = Measure("Pinned time + repeated operand", copy, full);

    Vm::Options preview;
    preview.TargetNode = doubled;
    auto partial = Vm::Compile(copy, {}, preview);
    Check(partial.Success && partial.Registers == 1 && !partial.UsesView && partial.TargetDims == 1,
          "Preview retained an unused output");
    Vm::Options mask;
    mask.PinMask = 1u << static_cast<unsigned>(Pin::Metallic);
    auto one = Vm::Compile(copy, {}, mask);
    Check(one.Success && one.Instructions == 1 && one.Registers == 1 && one.UsesTime && !one.UsesView,
          "Output mask did not restrict inputs");

    Fixture inputs;
    auto value = inputs.Add(Kind::Time);
    for (const auto kind : {Kind::Time, Kind::CameraDistance, Kind::PixelDepth, Kind::ObjectRadius,
                            Kind::PerInstanceRandom, Kind::PixelDepth})
        value = inputs.Add(Kind::Add, value, inputs.Add(kind));
    inputs.Connect(value, inputs.output, static_cast<size_t>(Pin::Roughness));
    auto special = Vm::Compile(inputs.graph, {});
    Check(special.Success && special.Instructions == 11 && special.UsesView && special.UsesTime,
          "Duplicate built-in input or missing flags");
    Check(special.Hash == 4627669513373648091ull, "VM layout changed for built-in inputs");
    Measure("Shared special inputs", inputs.graph, special);
#if (defined(_MSC_VER) && _ITERATOR_DEBUG_LEVEL == 0) || (defined(__GLIBCXX__) && !defined(_GLIBCXX_DEBUG))
    // Includes worker setup and node memoization, but not two separate vectors per unary instruction.
    Check(cost.Calls < 3u * full.Instructions, "Too many allocations for a prevalidated unary chain");
#endif
    std::cout << "PASS: VM register reuse, pinned outputs, overflow, serialization, sparse preview, cycle, mask, "
                 "operand packing\n";
}

