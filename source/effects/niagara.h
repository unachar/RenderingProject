#pragma once
#include "../assets/materialgraph.h"
#include "niagaramatter.h"
#include <DirectXMath.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Niagara
{
    enum class ParameterType
    {
        Bool,
        Int,
        Float,
        Vector2,
        Vector3,
        Vector4,
        Color
    };
    enum class ParameterScope
    {
        User,
        System,
        Emitter,
        Particles
    };

    struct Parameter
    {
        std::string Name;
        ParameterType Type = ParameterType::Float;
        ParameterScope Scope = ParameterScope::User;
        std::array<float, 4> Value{};
    };
    enum class ModuleKind
    {
        SpawnRate,
        Burst,
        Initialize,
        Velocity,
        Gravity,
        Drag,
        ColorOverLife,
        ScaleOverLife,
        Noise,
        GroundCollision,
        DeathEventSpawn,
        CustomGraph,
        ConeVelocity,
        PointAttraction,
        VortexForce,
        LimitVelocity,
        RenderRadialWave,
        RenderSpeedColor,
        CurlNoiseForce,
        BoxLocation,
        SpawnPerUnit,
        BeatBurst,
        PulseScale,
        VFXDistanceBudget,
        SurfaceSlide,
        SplineFlow,
        StaticMeshLocation,
        SkeletalMeshLocation,
        ImpactSplitBurst,
        SceneDepthCollision,
        MatterSpawnRate,
        ShapeLocation,
        SpriteRotation,
        WindForce,
        KillVolume,
        VelocityStretch,
        Count
    };
    enum class Attribute
    {
        Position,
        Velocity,
        Color,
        Size,
        Lifetime,
        CustomX,
        CustomY,
        Rotation
    };

    // Shape Location: Secondary[0]
    enum class SpawnShape
    {
        Sphere,
        Hemisphere,
        Cylinder,
        Cone,
        Torus,
        Disc,
        Count
    };

    // Kill Volume: Secondary[3]
    enum class KillMode
    {
        InsideBox,
        OutsideBox,
        InsideSphere,
        OutsideSphere,
        BehindPlane,
        Count
    };
    enum class Stage
    {
        ParticleSpawn,
        ParticleUpdate,
        SystemSpawn,
        SystemUpdate,
        EmitterSpawn,
        EmitterUpdate
    };

    struct CurveKey
    {
        float Time = 0;
        std::array<float, 4> Value{};
    };

    struct Module
    {
        uint64_t Id = 0;
        ModuleKind Kind = ModuleKind::SpawnRate;
        bool Enabled = true;
        std::array<float, 4> Value{};
        std::array<float, 4> Secondary{};
        MaterialGraph Graph;
        uint64_t OutputPin = 0;
        std::string ParameterName;
        std::string WriteParameter;
        Attribute Target = Attribute::Velocity;
        Stage ExecutionStage = Stage::ParticleUpdate;
        std::vector<CurveKey> Curve;
    };
    enum class RendererKind
    {
        Sprite,
        Mesh,
        Ribbon
    };
    enum class Backend
    {
        CPU,
        GPU
    };

    struct Emitter
    {
        uint64_t Id = 0;
        std::string Name = "Emitter";
        std::array<float, 2> Position{};
        bool Enabled = true, Solo = false, LocalSpace = true;
        float Start = 0, End = 5;
        uint32_t MaxParticles = 10000;
        RendererKind Renderer = RendererKind::Sprite;
        AssetHandle Material = 0;
        Backend Simulation = Backend::CPU;
        std::vector<Module> Modules;
    };

    struct System
    {
        std::string Name = "Niagara System";
        float Duration = 5;
        bool Loop = true;
        uint32_t Seed = 1;
        std::vector<Emitter> Emitters;
        std::vector<Parameter> Parameters;
        std::vector<Module> Modules;
    };

    struct Particle
    {
        DirectX::XMFLOAT3 Position{}, Velocity{};
        DirectX::XMFLOAT3 ImpactNormal{}, ImpactVelocity{};
        float ImpactSpeed = 0;
        DirectX::XMFLOAT2 Custom{};
        DirectX::XMFLOAT4 Color{1, 1, 1, 1};
        float Size = 0.1f, Age = 0, Lifetime = 2;
        uint64_t EmitterId = 0, Id = 0;
        float InitialSize = 0.1f;
        DirectX::XMFLOAT4 InitialColor{1, 1, 1, 1};
        float Rotation = 0, RotationRate = 0; // Degrees and degrees per second in the sprite plane.
        float Stretch = 1;                    // Sprite length along its motion, relative to Size.
    };

    struct SpawnTriangle
    {
        DirectX::XMFLOAT3 A, B, C;
        float CumulativeArea = 0;
    };

    struct SceneDepthSnapshot
    {
        DirectX::XMFLOAT4X4 ViewProjection{}, InverseViewProjection{};
        const float* Pixels = nullptr;
        uint32_t Width = 0, Height = 0, RowStride = 0;
    };

    class Runtime
    {
      public:
        void Reset(const System& system);
        void SetMatterInput(const MatterSpawn::Input& input) { m_MatterInput = input; }
        void SetSceneDepth(const SceneDepthSnapshot* depth) { m_SceneDepth = depth; }
        void SetStaticSpawnSurface(const std::vector<SpawnTriangle>* triangles) { m_StaticSpawnSurface = triangles; }
        void SetSkeletalSpawnPoints(const std::vector<DirectX::XMFLOAT3>* points) { m_SkeletalSpawnPoints = points; }
        void Seek(float time);
        void Advance(float seconds);
        bool SetUserFloat(const std::string& name, float value);
        void SetCameraPosition(const DirectX::XMFLOAT3* position)
        {
            m_HasCameraPosition = position != nullptr;
            if (position)
            {
                m_CameraPosition = *position;
            }
        }

        void SetTransform(const DirectX::XMFLOAT4X4& transform)
        {
            m_Transform = transform;
        }

        struct CompiledGraph;

        bool UpdateSeek(size_t maxSteps = 240);

        float Time() const
        {
            return static_cast<float>(m_Step) / 60.0f;
        }

        bool Seeking() const
        {
            return !m_Failed && m_Step < m_TargetStep;
        }

        bool Failed() const
        {
            return m_Failed;
        }

        const std::vector<Particle>& Particles() const
        {
            return m_Particles;
        }

        uint64_t Dropped() const
        {
            return m_Dropped;
        }

        const std::string& Diagnostic() const
        {
            return m_Diagnostic;
        }

      private:
        void Step();
        void Spawn(size_t emitter, uint32_t count, const DirectX::XMFLOAT3* position = nullptr,
                   const DirectX::XMFLOAT3* worldOffset = nullptr,
                   const DirectX::XMFLOAT3* eventVelocity = nullptr);
        std::array<float, 4> Values(const Module& module, size_t emitter) const;
        void ApplyGraph(const Module& module, Particle& particle, size_t emitter);
        void ExecuteParameterModule(const Module& module, size_t emitter);
        void CompileCustomGraphs();
        const Parameter* RuntimeParameter(const std::string& name, size_t emitter) const;
        System m_System;
        System m_Definition;
        std::unordered_map<uint64_t, std::shared_ptr<CompiledGraph>> m_CompiledGraphs;
        std::vector<Particle> m_Particles;
        std::vector<double> m_SpawnRemainders;
        std::vector<uint32_t> m_LiveCounts;
        std::vector<std::vector<Parameter>> m_EmitterParameters;
        std::vector<bool> m_EmitterSpawned;
        uint64_t m_Step = 0, m_TargetStep = 0, m_Dropped = 0, m_NextParticle = 1;
        uint32_t m_Random = 1;
        double m_Accumulator = 0;
        std::string m_Diagnostic;
        bool m_Failed = false;
        MatterSpawn::Input m_MatterInput{};
        const SceneDepthSnapshot* m_SceneDepth = nullptr;
        const std::vector<SpawnTriangle>* m_StaticSpawnSurface = nullptr;
        const std::vector<DirectX::XMFLOAT3>* m_SkeletalSpawnPoints = nullptr;
        DirectX::XMFLOAT3 m_CameraPosition{};
        bool m_HasCameraPosition = false;
        DirectX::XMFLOAT3 m_PreviousSpawnOrigin{};
        bool m_HasPreviousSpawnOrigin = false;
        DirectX::XMFLOAT4X4 m_Transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    };

    System MakeDefaultSystem();
    bool RenameParameter(System& system, size_t index, const std::string& name);
    bool Validate(const System& system, std::string& diagnostic);
    bool Load(const std::filesystem::path& path, System& system, std::string& diagnostic);
    bool Save(const std::filesystem::path& path, const System& system, std::string& diagnostic);
    const char* ModuleName(ModuleKind kind);
    bool SupportsGraphNode(MaterialNodeKind kind);

    struct GraphNodeValue
    {
        std::array<float, 4> Value{};
        int Components = 0;
    };

    // The value of every node of a custom graph for one particle, for display in the editor.
    std::unordered_map<uint64_t, GraphNodeValue> InspectGraph(const Module& module, const System& system,
                                                              const Particle& particle, float time);

    // Problems that belong to one node of a custom graph. Validate() reports only the first problem it finds.
    std::vector<MaterialGraphDiagnostic> DiagnoseGraph(const Module& module, const System& system);

    // Built-in names that parameter nodes can read, with their component counts.
    struct BuiltinInput
    {
        const char* Name;
        int Components;
        const char* Description;
    };
    std::span<const BuiltinInput> BuiltinInputs();
    Module MakeModule(ModuleKind kind);
    uint64_t NextId(const System& system);
}
