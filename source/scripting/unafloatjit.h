#pragma once

#include "unacompiler.h"
#include <cstddef>
#include <cstring>
#include <memory>
#if defined(_WIN32) && defined(_M_X64)
#include <windows.h>
#endif

namespace Una
{
    // Leaf functions only. No branches, writes, calls, or immediate data from the script.
    struct FloatKernel
    {
        using Entry = float (*)(const Value* args, const Value* constants);
        std::shared_ptr<void> Code;
        uint32_t Cost = 0;

        static FloatKernel Compile([[maybe_unused]] const CompiledProgram& program,
                                   [[maybe_unused]] const CompiledFunctionInfo& fn)
        {
#if defined(_WIN32) && defined(_M_X64)
            if (fn.ReturnType != ValueType::Float || fn.LocalSlotCount != fn.ParameterTypes.size())
                return {};

            // Windows x64: RCX = arguments, RDX = constants, XMM0..5 = volatile expression stack.
            std::vector<unsigned char> bytes;
            unsigned depth = 0;
            for (uint32_t i = 0; i < 64 && fn.EntryIp + i < program.Instructions.size(); ++i)
            {
                const auto& op = program.Instructions[fn.EntryIp + i];
                const bool arithmeticOp =
                    op.Op == OpCode::AddFloat || op.Op == OpCode::SubFloat || op.Op == OpCode::MulFloat;
                const bool direct = arithmeticOp && op.Flags != 0; // Load the right operand, then operate.
                if (direct || op.Op == OpCode::LoadLocal || op.Op == OpCode::PushConst)
                {
                    const bool local = direct ? op.Flags == Instruction::kLocalOperand : op.Op == OpCode::LoadLocal;
                    const size_t slot = direct ? op.OperandB : op.OperandA;
                    if (depth >= 6 || slot >= (local ? fn.ParameterTypes.size() : program.Constants.size()))
                        return {};
                    if ((local ? fn.ParameterTypes[slot] : program.Constants[slot].Type) != ValueType::Float)
                        return {};
                    const size_t offset = sizeof(Value) * slot + offsetof(Value, VectorValue);
                    if (offset > INT32_MAX) return {};
                    // movss xmm[depth], [rcx/rdx + disp32]
                    bytes.insert(bytes.end(), {0xf3, 0x0f, 0x10,
                        static_cast<unsigned char>((local ? 0x81 : 0x82) | (depth << 3))});
                    for (int shift = 0; shift < 32; shift += 8)
                        bytes.push_back(static_cast<unsigned char>(offset >> shift));
                    ++depth;
                }
                if (op.Op == OpCode::LoadLocal || op.Op == OpCode::PushConst)
                {
                    continue;
                }
                if (arithmeticOp)
                {
                    if (depth < 2) return {};
                    --depth;
                    const unsigned char arithmetic = op.Op == OpCode::AddFloat ? 0x58 :
                                                     op.Op == OpCode::SubFloat ? 0x5c : 0x59;
                    bytes.insert(bytes.end(), {0xf3, 0x0f, arithmetic,
                        static_cast<unsigned char>(0xc0 | ((depth - 1) << 3) | depth)});
                }
                else if (op.Op == OpCode::Return && op.OperandA == 1 && depth == 1)
                {
                    bytes.push_back(0xc3);
                    std::shared_ptr<void> code(VirtualAlloc(nullptr, bytes.size(), MEM_RESERVE | MEM_COMMIT,
                                                            PAGE_READWRITE),
                                               [](void* p) { if (p) VirtualFree(p, 0, MEM_RELEASE); });
                    if (!code) return {};
                    std::memcpy(code.get(), bytes.data(), bytes.size());
                    DWORD previous = 0;
                    if (!VirtualProtect(code.get(), bytes.size(), PAGE_EXECUTE_READ, &previous) ||
                        !FlushInstructionCache(GetCurrentProcess(), code.get(), bytes.size()))
                        return {};
                    return {std::move(code), i + 1};
                }
                else
                {
                    return {};
                }
            }
#endif
            return {};
        }
    };
}
