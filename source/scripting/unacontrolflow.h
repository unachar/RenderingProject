#pragma once
#include "unacompiler.h"

namespace Una::ControlFlow
{
    // Follow patched branches, including switch fallthrough, breaks and loop back edges.
    inline bool CanReachFunctionEnd(const std::vector<Instruction>& instructions, uint32_t entry)
    {
        const uint32_t end = static_cast<uint32_t>(instructions.size());
        std::vector<bool> visited(end - entry);
        std::vector<uint32_t> pending{entry};
        while (!pending.empty())
        {
            const uint32_t ip = pending.back();
            pending.pop_back();
            if (ip == end)
            {
                return true;
            }
            if (ip < entry || ip > end || visited[ip - entry])
            {
                continue;
            }
            visited[ip - entry] = true;
            const auto& inst = instructions[ip];
            switch (inst.Op)
            {
                case OpCode::Return:
                    continue;
                case OpCode::Jump:
                    pending.push_back(inst.OperandA);
                    continue;
                case OpCode::JumpIfFalse:
                case OpCode::JumpIfTrue:
                case OpCode::JumpIfFalsePeek:
                case OpCode::JumpIfTruePeek:
                    pending.push_back(inst.OperandA);
                    break;
                default:
                    break;
            }
            pending.push_back(ip + 1);
        }
        return false;
    }
}
