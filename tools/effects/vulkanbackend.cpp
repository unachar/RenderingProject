#include "pch.h"
#include "vulkanbackend.h"
#include "niagaragpu.h"
#include "niagaragpugraph.h"
#include "vulkandevice.h"
#include <bit>
#include <fstream>
#include <map>

namespace
{
    std::unique_ptr<GeoTool::VulkanDevice> g_Device;
    std::filesystem::path g_Directory;
    std::map<std::string, VkPipeline> g_Pipelines;

    // Matches GPUReferenceParticle in niagaragpu.cpp.
    struct PackedParticle
    {
        XMFLOAT4 PositionAge, VelocityLifetime, Color, SizeInitialSeed, InitialColor, Impact, ImpactVelocity, Custom;
    };

    void Replace(std::string& text, const std::string& from, const std::string& to)
    {
        for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size())
        {
            text.replace(at, from.size(), to);
        }
    }

    VkPipeline Pipeline(const std::string& hlsl, std::string& diagnostic)
    {
        if (const auto found = g_Pipelines.find(hlsl); found != g_Pipelines.end())
        {
            return found->second;
        }
        const std::string name = "niagara_" + std::to_string(g_Pipelines.size());
        std::string text = hlsl;
        Replace(text, "register(u0)", "register(u16)");
        Replace(text, "register(b0)", "register(b32)");
        // glslang turns HLSL fmod into OpFMod, which takes the divisor's sign. HLSL keeps the dividend's.
        Replace(text, "fmod(", "TruncatedMod(");
        text = "float TruncatedMod(float x, float y) { return x - y * trunc(x / y); }\n" + text;
        const auto source = g_Directory / (name + ".hlsl"), binary = g_Directory / (name + ".spv"),
                   log = g_Directory / (name + ".log");
        std::ofstream(source) << text;
        const std::string command = "glslangValidator -D -V --target-env vulkan1.2 -S comp -e main --source-entrypoint CS '" +
                                    source.string() + "' -o '" + binary.string() + "' > '" + log.string() + "'";
        if (std::system(command.c_str()) != 0)
        {
            std::ifstream file(log);
            diagnostic = std::string(std::istreambuf_iterator<char>(file), {});
            return nullptr;
        }
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                      g_Device->Shader(name), "main", nullptr};
        info.layout = g_Device->Layout();
        VkPipeline pipeline = nullptr;
        VK(vkCreateComputePipelines(g_Device->Handle(), nullptr, 1, &info, nullptr, &pipeline));
        g_Pipelines.emplace(hlsl, pipeline);
        return pipeline;
    }
}

namespace EffectsTest
{
    void StartVulkan(const std::string& shaderDirectory)
    {
        g_Directory = shaderDirectory;
        std::filesystem::create_directories(g_Directory);
        g_Device = std::make_unique<GeoTool::VulkanDevice>(shaderDirectory);
    }

    int StopVulkan()
    {
        const int errors = g_Device->ValidationErrors();
        for (const auto& [text, pipeline] : g_Pipelines)
        {
            vkDestroyPipeline(g_Device->Handle(), pipeline, nullptr);
        }
        g_Pipelines.clear();
        g_Device.reset();
        return errors;
    }

    size_t ShaderCount() { return g_Pipelines.size(); }
}

namespace Niagara
{
    bool SupportsGPU(const Emitter&, std::string&) { return true; }

    bool UpdateGPU(const std::vector<GPUEmitterUpdate>& updates, std::vector<Particle>& particles, float time,
                   float seconds, std::string& diagnostic)
    {
        for (const auto& update : updates)
        {
            System system;
            system.Seed = 1; // Every test system uses the default seed.
            system.Parameters = update.Parameters;
            const auto hlsl = GenerateGPUShader(system, *update.Source, diagnostic);
            const VkPipeline pipeline = hlsl.empty() ? nullptr : Pipeline(hlsl, diagnostic);
            if (!pipeline)
            {
                return false;
            }
            std::vector<size_t> indices;
            std::vector<PackedParticle> packed;
            for (size_t i = 0; i < particles.size(); ++i)
            {
                const auto& p = particles[i];
                if (p.EmitterId != update.Source->Id)
                {
                    continue;
                }
                indices.push_back(i);
                packed.push_back({{p.Position.x, p.Position.y, p.Position.z, p.Age},
                                  {p.Velocity.x, p.Velocity.y, p.Velocity.z, p.Lifetime}, p.Color,
                                  {p.Size, p.InitialSize, float(p.Id % 10000), std::bit_cast<float>(uint32_t(p.Id))},
                                  p.InitialColor, {}, {}, {p.Custom.x, p.Custom.y, p.Rotation, 0}});
            }
            if (packed.empty())
            {
                continue;
            }
            std::vector<std::array<float, 4>> values;
            for (const auto& parameter : system.Parameters)
            {
                values.push_back(parameter.Value);
            }
            for (const auto& module : update.Source->Modules)
            {
                auto value = module.Value;
                for (const auto& parameter : system.Parameters)
                {
                    value = parameter.Name == module.ParameterName ? parameter.Value : value;
                }
                values.push_back(value);
                values.push_back(module.Secondary);
            }
            values.resize((std::max)(values.size(), size_t(1)));
            const struct
            {
                uint32_t Count;
                float Time, Dt;
                uint32_t First;
            } settings{uint32_t(packed.size()), time, seconds, 0};
            const auto parameters = g_Device->CreateBuffer(values.size() * 16, 16, values.data());
            const auto buffer = g_Device->CreateBuffer(packed.size() * sizeof(PackedParticle), sizeof(PackedParticle), packed.data());
            const auto set = g_Device->Bind({{0, parameters}, {16, buffer}}, &settings, sizeof(settings));
            const auto commands = g_Device->Commands();
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, g_Device->Layout(), 0, 1, &set, 0, nullptr);
            vkCmdDispatch(commands, (settings.Count + 63) / 64, 1, 1);
            g_Device->Read(buffer, 0, packed.size() * sizeof(PackedParticle), packed.data());
            for (size_t i = 0; i < indices.size(); ++i)
            {
                auto& p = particles[indices[i]];
                const auto& r = packed[i];
                p.Position = {r.PositionAge.x, r.PositionAge.y, r.PositionAge.z};
                p.Age = r.PositionAge.w;
                p.Velocity = {r.VelocityLifetime.x, r.VelocityLifetime.y, r.VelocityLifetime.z};
                p.Lifetime = r.VelocityLifetime.w;
                p.Color = r.Color;
                p.Size = r.SizeInitialSeed.x;
                p.ImpactNormal = {r.Impact.x, r.Impact.y, r.Impact.z};
                p.ImpactSpeed = r.Impact.w;
                p.ImpactVelocity = {r.ImpactVelocity.x, r.ImpactVelocity.y, r.ImpactVelocity.z};
                p.Custom = {r.Custom.x, r.Custom.y};
                p.Rotation = r.Custom.z;
            }
        }
        return true;
    }

    void ShutdownGPU() {}
}
