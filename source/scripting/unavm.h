#pragma once

#include "unatypes.h"
#include "unacompiler.h"
#include "unafloatjit.h"
#include "ecs.h"
#include <DirectXMath.h>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace Una
{
    enum class ConsoleLogLevel : uint8_t
    {
        Info = 0,
        Warning,
        Error,
    };

    struct ConsoleLogEntry
    {
        ConsoleLogLevel Level = ConsoleLogLevel::Info;
        float TimeSeconds = 0.0f;
        uint32_t EntityId = UINT32_MAX;
        std::string Message;
    };

    struct CallFrame
    {
        uint32_t ReturnIp = 0;
        int32_t FunctionIndex = -1;
        uint32_t FrameBase = 0;
    };

    struct SuspendedExecution
    {
        int32_t Function = -1;
        uint32_t Ip = 0;
        uint32_t Base = 0;
        float Delay = 0;
        std::vector<Value> Values;
        std::vector<CallFrame> Frames;
    };

    // Arrays are shared by reference. Values refer to them by position + 1.
    struct ScriptArray
    {
        ValueType Type = ValueType::FloatArray;
        std::vector<Value> Items;
    };

    struct ScriptRuntimeInstance
    {
        std::shared_ptr<CompiledProgram> Program;
        uint64_t CompiledSourceHash = 0;
        uint64_t CompiledRevision = 0; // Last checked ScriptComponent::Revision.
        std::string CompiledAssetPath;
        uint64_t PlaySession = 0;

        std::vector<Value> Globals;
        std::vector<std::string> StringPool;
        std::vector<ScriptArray> Arrays;
        size_t ArrayElements = 0;
        size_t ArrayCollectThreshold = 64;
        std::vector<Value> Stack;
        std::vector<CallFrame> CallFrames;
        std::deque<SuspendedExecution> Tasks;
        SuspendedExecution DebugFrame;
        int BreakLine = 0;
        bool Resume = false;
        bool Step = false;
        uint32_t LastUpdateSteps = 0;
        std::vector<FloatKernel> FloatKernels;

        bool GlobalsInitialized = false;
        bool Started = false;
        bool HasCompileError = false;
        bool HasRuntimeError = false;
        int RuntimeErrorLine = 1;
        std::string RuntimeErrorMessage;
        std::vector<Diagnostic> CompileDiagnostics;

        double LastCompileMilliseconds = 0.0;
        double LastUpdateMicroseconds = 0.0;
    };

    class VirtualMachine
    {
      private:
        inline static float s_PlayTimeSeconds = 0.0f;
        inline static float s_CurrentDeltaTime = 1.0f / 60.0f;
        inline static std::vector<Registry::EntityRef> s_RuntimeSpawnedEntities;
        inline static std::deque<ConsoleLogEntry> s_ConsoleLogs;

      public:
        static constexpr uint32_t kMaxInstructionsPerCall = 1000000;
        static constexpr size_t kMaxCallDepth = 64;
        static constexpr size_t kMaxConsoleLogs = 256;

        static void ResetPlaySession();
        static void AdvancePlayTime(float deltaTime);
        static float GetPlayTimeSeconds();
        static void DestroyRuntimeSpawnedEntities();

        static void AppendConsoleLog(ConsoleLogLevel level, EntityID entity, const std::string& message);
        static const std::deque<ConsoleLogEntry>& GetConsoleLogs();
        static void ClearConsoleLogs();

        static bool InitializeInstance(ScriptRuntimeInstance& instance, const std::shared_ptr<CompiledProgram>& program,
                                       EntityID entity, const std::vector<SerializedPropertyValue>& propertyOverrides);

        static void ApplyPropertyOverrides(ScriptRuntimeInstance& instance,
                                           const std::vector<SerializedPropertyValue>& propertyOverrides);

        static bool InvokeOnStart(ScriptRuntimeInstance& instance, EntityID entity);
        static bool InvokeOnUpdate(ScriptRuntimeInstance& instance, EntityID entity, float deltaTime);
        static bool InvokeOnDestroy(ScriptRuntimeInstance& instance, EntityID entity);
        static bool InvokeOnFixedUpdate(ScriptRuntimeInstance& instance, EntityID entity, float fixedDeltaTime);
        // OnCollisionEnter などを呼ぶ。normal は相手から自分へ向かう（自分を押し出す向き）
        static bool InvokeContactCallback(ScriptRuntimeInstance& instance, EntityID entity, ContactCallback callback,
                                          EntityID other, const DirectX::XMFLOAT3& point,
                                          const DirectX::XMFLOAT3& normal);

        static bool ExecuteFunction(ScriptRuntimeInstance& instance, EntityID selfEntity, int32_t functionIndex,
                                    const Value* args, size_t argCount, Value* outReturnValue = nullptr,
                                    SuspendedExecution* continuation = nullptr, bool debugUpdate = false);

        static std::string FormatValueToString(const ScriptRuntimeInstance& instance, const Value& value);
    };
}
