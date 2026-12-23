#pragma once

#include "unatypes.h"
#include "unaapi.h"
#include "unalexer.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Una
{
    enum class OpCode : uint8_t
    {
        Nop = 0,
        PushConst,
        Pop,
        Dup,

        LoadLocal,
        StoreLocal,
        LoadGlobal,
        StoreGlobal,

        PushSelf,
        PushSelfTransform,

        GetComponentSelf,
        HasComponentSelf,
        AddComponentSelf,

        GetComponentEntity,
        HasComponentEntity,
        AddComponentEntity,

        ConstructFloat2,
        ConstructFloat3,
        ConstructFloat4,

        GetMemberField,
        SetMemberField,
        SetLocalVecElem,
        SetGlobalVecElem,
        SetCompVecElem,

        IntToFloat,
        FloatToInt,
        ToBool,
        ToString,

        NegateInt,
        NegateFloat,
        NegateVector,
        LogicalNot,

        AddInt,
        SubInt,
        MulInt,
        DivInt,
        ModInt,

        AddFloat,
        SubFloat,
        MulFloat,
        DivFloat,
        ModFloat,

        AddVec,
        SubVec,
        MulVec,
        DivVec,
        MulVecScalar,
        DivVecScalar,
        MulScalarVec,

        ConcatString,

        EqInt,
        NeqInt,
        LtInt,
        LeInt,
        GtInt,
        GeInt,

        EqFloat,
        NeqFloat,
        LtFloat,
        LeFloat,
        GtFloat,
        GeFloat,

        EqBool,
        NeqBool,
        EqString,
        NeqString,
        EqHandle,
        NeqHandle,
        EqVec,
        NeqVec,

        Jump,
        JumpIfFalse,
        JumpIfTrue,
        JumpIfFalsePeek,
        JumpIfTruePeek,

        CallUser,
        CallBuiltinStatic,
        CallBuiltinMethod,
        Schedule,
        Wait,
        Return,

        // OperandA = array type. NewArray takes OperandB elements from the stack, NewArraySized a length.
        NewArray,
        NewArraySized,
        // array, index -> element. The Peek form keeps array and index for the store of a compound assignment.
        LoadElement,
        LoadElementPeek,
        // array, index, value -> (value if OperandB)
        StoreElement,
        ArrayLength,
        // vector, scalar -> vector with component OperandB replaced
        InsertVecElem,
        // OperandA = result dimension, OperandB = two bits per source component
        Swizzle,

        BitAndInt,
        BitOrInt,
        BitXorInt,
        BitNotInt,
        ShiftLeftInt,
        ShiftRightInt,
    };

    struct Instruction
    {
        // Arithmetic and comparisons can read their right operand directly: OperandB is its local slot or
        // constant index. Without a flag it is on top of the stack.
        static constexpr uint8_t kLocalOperand = 1;
        static constexpr uint8_t kConstantOperand = 2;

        OpCode Op = OpCode::Nop;
        uint8_t Flags = 0;
        uint16_t OperandB = 0;
        uint32_t OperandA = 0;
        int32_t SourceLine = 1;
    };

    struct GlobalVariableInfo
    {
        std::string Name;
        ValueType Type = ValueType::Float;
        uint16_t Slot = 0;
        bool IsConst = false;
        bool IsEditable = false;
    };

    // For the debugger: a slot is reused by variables of later scopes, so each one is valid in an instruction range.
    struct LocalVariableInfo
    {
        std::string Name;
        ValueType Type = ValueType::Void;
        uint16_t Slot = 0;
        uint32_t BeginIp = 0;
        uint32_t EndIp = 0;
    };

    struct CompiledFunctionInfo
    {
        bool IsCoroutine = false;
        std::string Name;
        ValueType ReturnType = ValueType::Void;
        std::vector<ValueType> ParameterTypes;
        std::vector<std::string> ParameterNames;
        uint16_t RequiredParameterCount = 0; // The rest have default values.
        uint32_t EntryIp = 0;
        uint16_t LocalSlotCount = 0;
        std::vector<LocalVariableInfo> Locals;
    };

    // 物理の接触で呼ばれるコールバック（Unity と同じ名前）
    enum class ContactCallback : uint8_t
    {
        CollisionEnter = 0, // OnCollisionEnter
        CollisionStay,      // OnCollisionStay
        CollisionExit,      // OnCollisionExit
        TriggerEnter,       // OnTriggerEnter
        TriggerStay,        // OnTriggerStay
        TriggerExit,        // OnTriggerExit
        Count
    };

    const char* GetContactCallbackName(ContactCallback callback);

    struct ContactCallbackEntry
    {
        int32_t FunctionIndex = -1; // 定義されていなければ -1
        // 受け取る引数の数。0：()、1：(Entity other)、3：(Entity other, float3 point, float3 normal)
        uint8_t ArgumentCount = 0;
    };

    struct CompiledProgram
    {
        std::vector<Instruction> Instructions;
        std::vector<Value> Constants;
        std::vector<std::string> StringLiterals;
        std::vector<GlobalVariableInfo> Globals;
        std::vector<EditablePropertyInfo> EditableProperties;
        std::vector<CompiledFunctionInfo> Functions;

        int32_t InitGlobalsFunctionIndex = -1;
        int32_t OnStartFunctionIndex = -1;
        int32_t OnUpdateFunctionIndex = -1;
        bool OnUpdateTakesDeltaTime = false;
        int32_t OnDestroyFunctionIndex = -1;
        // 物理の固定ステップごとに呼ばれる（Unity の FixedUpdate）
        int32_t OnFixedUpdateFunctionIndex = -1;
        bool OnFixedUpdateTakesDeltaTime = false;
        std::array<ContactCallbackEntry, static_cast<size_t>(ContactCallback::Count)> ContactCallbacks{};

        const ContactCallbackEntry& GetContactCallback(ContactCallback callback) const
        {
            return ContactCallbacks[static_cast<size_t>(callback)];
        }

        int32_t FindFunction(const std::string& name) const
        {
            for (size_t i = 0; i < Functions.size(); ++i)
            {
                if (Functions[i].Name == name)
                {
                    return static_cast<int32_t>(i);
                }
            }
            return -1;
        }
    };

    struct EditorSymbolInfo
    {
        std::string Name;
        ValueType Type = ValueType::Void;
        bool IsFunction = false;
        std::string Signature;
    };

    class Compiler
    {
      public:
        static bool Compile(const std::string& source, CompiledProgram& outProgram,
                            std::vector<Diagnostic>& outDiagnostics);

        // Editor IntelliSense helper: collects visible user variables/functions and resolves the
        // ValueType of an expression immediately preceding a '.' at dotByteOffset.
        static void CollectVisibleSymbols(const std::string& source, size_t cursorByteOffset,
                                          std::vector<EditorSymbolInfo>& outSymbols);

        static bool InferReceiverTypeBeforeDot(const std::string& source, size_t dotByteOffset,
                                               ValueType& outReceiverType);
    };
}
