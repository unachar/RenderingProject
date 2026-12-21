// Built by test_bloom_pyramid_demand.py. Record the real engine command stream;
// validate every subresource state and compare the dependency graph seen by BloomCombine.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using UINT = unsigned;
constexpr UINT kMaxBloomLevels = 8, kBloomTablesPerFrame = 18;
constexpr UINT kRead = 3, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS = 4;
struct ID3D12Resource
{
    std::array<UINT, 8> states{};
    std::array<std::string, 8> values{};
    UINT mips = 1;
    bool available = true;
    ID3D12Resource* Get() { return available ? this : nullptr; }
    void reset(UINT n, UINT state)
    {
        mips = n;
        states.fill(state);
        values.fill("");
    }
} s_PostA, s_PostB, s_BloomDown, s_BloomUp, s_FlareVisibility, scene, depth, cloud;
struct Handle
{
    Handle* Get() { return this; }
} s_BloomRoot, s_BloomDownPso, s_BloomUpPso, s_BloomCombinePso, s_BloomCombineCachedPso, s_BloomVisibilityPso, s_BloomHeap;
using ID3D12DescriptorHeap = Handle;
UINT s_Width, s_Height, s_BloomWidth, s_BloomHeight, s_BloomLevels;
struct Quality
{
    bool WeatherEnabled, LensFlare, Diffusion, Sun, Moon, Cloud;
    float BloomThreshold=.25f, BloomRadius=.8f, BloomIntensity=.5f, LensFlareIntensity=1, LensFlareHalo=.5f,
        RainIntensity=.4f, SnowFall=.3f, WindX=.1f, DiffusionAmount=.5f, DiffusionRadius=8;
} quality;
bool isProcedural = false;
float proceduralRain = 0, proceduralSnow = 0, proceduralWind = 0, shelterExposure = 1;
UINT simulatedWorldWeather = 0;
namespace RenderQuality
{
    const Quality& Get() { return quality; }
    float GetEffectiveRain() { return isProcedural ? proceduralRain : quality.RainIntensity; }
    float GetEffectiveSnowFall() { return isProcedural ? proceduralSnow : quality.SnowFall; }
    float GetEffectiveWindX() { return isProcedural ? proceduralWind : quality.WindX; }
    float GetScreenRain() { return GetEffectiveRain() * shelterExposure; }
    float GetScreenSnow() { return GetEffectiveSnowFall() * shelterExposure; }
}
namespace CloudRenderer { ID3D12Resource* GetRenderedCloudResource(UINT) { return quality.Cloud ? &cloud : nullptr; } }
namespace World { float GetRawDeltaTime() { return 0; } }
struct CD3DX12_RESOURCE_BARRIER
{
    ID3D12Resource* resource;
    UINT before, after, mip;
    static CD3DX12_RESOURCE_BARRIER Transition(ID3D12Resource* r, UINT b, UINT a, UINT m = ~0u)
    {
        return {r, b, a, m};
    }
};
using D3D12_RESOURCE_BARRIER = CD3DX12_RESOURCE_BARRIER;
using View = std::pair<ID3D12Resource*, UINT>;
struct Table { std::vector<View> srvs; View target; };
Table WriteBloomTable(UINT, std::initializer_list<View> srvs, ID3D12Resource* out, UINT mip)
{
    return {srvs, {out, mip}};
}
#include "constants.inl"
struct ID3D12GraphicsCommandList
{
    void SetDescriptorHeaps(UINT, ID3D12DescriptorHeap**) {}
    void SetComputeRootSignature(Handle*) {}
    void SetComputeRoot32BitConstants(UINT root, UINT, const void* data, UINT)
    {
        if (!root) std::memcpy(&cb, data, sizeof(cb));
    }
    void SetComputeRootDescriptorTable(UINT, Table t) { table = t; }
    void SetPipelineState(Handle* h) { pso = h; }
    void ResourceBarrier(UINT count, const D3D12_RESOURCE_BARRIER* barriers)
    {
        for (UINT i = 0; i < count; ++i) {
            const auto& b = barriers[i];
            assert(b.mip == ~0u || b.mip < b.resource->mips);
            for (UINT m = 0; m < b.resource->mips; ++m) if (b.mip == ~0u || b.mip == m) {
                assert(b.resource->states[m] == b.before);
                b.resource->states[m] = b.after;
            }
        }
    }
    std::string sample(UINT i)
    {
        auto [r, m] = table.srvs.at(i);
        assert(r && m < r->mips && r->states[m] == kRead && !r->values[m].empty());
        return r->values[m];
    }
    void Dispatch(UINT x, UINT y, UINT z)
    {
        auto [out, m] = table.target;
        assert(m < out->mips && out->states[m] == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (pso == s_BloomVisibilityPso.Get()) {
            assert(x == 1 && y == 1 && z == 1 && out == &s_FlareVisibility && m == 0);
            assert(cb.Flags == flags && (flags & 80) && sample(3) == "depth");
            if (flags & 128) assert(sample(4) == "C");
            out->values[m] = "current";
            ++vis;
            return;
        }
        assert(x == (cb.DestinationWidth + 7)/8 && y == (cb.DestinationHeight + 7)/8 && z == 1);
        if (pso == s_BloomDownPso.Get() || pso == s_BloomUpPso.Get()) {
            assert(cb.DestinationWidth == std::max(1u, s_BloomWidth >> m));
            assert(cb.DestinationHeight == std::max(1u, s_BloomHeight >> m));
            const bool firstSceneRead = pso == s_BloomDownPso.Get() && m == 0;
            assert(cb.Flags == (firstSceneRead ? 0u : kBloomBoundedMipInput));
            if (!firstSceneRead) {
                for (const auto& view : table.srvs) assert(view.first == &s_BloomDown || view.first == &s_BloomUp);
            }
            std::string node = "D" + sample(0);
            if (pso == s_BloomUpPso.Get()) {
                node = "U(" + sample(0) + "," + sample(1) + ")"; ++up;
            } else { ++down; }
            out->values[m] = node;
        } else {
            assert(cb.Flags == flags);
            assert(pso == s_BloomCombinePso.Get() || pso == s_BloomCombineCachedPso.Get());
            if (pso == s_BloomCombineCachedPso.Get()) assert(vis == 1 && sample(5) == "current");
            else assert(!vis && !table.srvs.at(5).first);
            assert(cb.RainIntensity == (quality.WeatherEnabled ? RenderQuality::GetScreenRain() : 0));
            assert(cb.SnowIntensity == (quality.WeatherEnabled ? RenderQuality::GetScreenSnow() : 0));
            assert(cb.WindX == RenderQuality::GetEffectiveWindX());
            const std::string b = (flags & 1) ? sample(1) : "-";
            const std::string f = (flags & 2) ? sample(2) : "-";
            assert(!!table.srvs[1].first == bool(flags & 1) && !!table.srvs[2].first == bool(flags & 2));
            if (flags & 128) assert(sample(4) == "C");
            out->values[m] = sample(0) + ":" + b + ":" + f;
            ++combine;
        }
    }
    BloomConstants cb{};
    Table table;
    Handle* pso{};
    UINT down{}, up{}, combine{}, flags{}, vis{};
};
void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, UINT before, UINT after)
{
    auto b = CD3DX12_RESOURCE_BARRIER::Transition(r, before, after);
    list->ResourceBarrier(1, &b);
}
FlareSourceConstants ComputeSunFlare(const Quality& q) { FlareSourceConstants f{}; f.Visible = q.Sun; return f; }
FlareSourceConstants ComputeMoonFlare(const Quality& q) { FlareSourceConstants f{}; f.Visible = q.Moon; return f; }
ID3D12Resource* BloomResultResource() { return s_BloomLevels == 1 ? &s_BloomDown : &s_BloomUp; }
UINT BindWeatherBloom(ID3D12GraphicsCommandList*, UINT) { return simulatedWorldWeather; }
#include "record.inl"

int main()
{
    UINT count = 0;
    for (UINT levels = 1; levels <= 8; ++levels) {
        s_BloomDown.reset(levels, kRead);
        s_BloomUp.reset(levels, kRead);
        s_BloomLevels = levels;
        s_Width = 1919; s_Height = 1079; s_BloomWidth = s_Width / 2; s_BloomHeight = s_Height / 2;
        scene.reset(1, kRead); scene.values[0] = "S";
        cloud.reset(1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); cloud.values[0] = "C";
        s_PostA.reset(1, kRead); s_PostB.reset(1, kRead);
        s_FlareVisibility.reset(1, kRead); depth.reset(1, kRead); depth.values[0] = "depth";
        for (UINT path = 0; path < 3; ++path)
        for (UINT mode = 0; mode < 4; ++mode) for (UINT mask = 0; mask < 256; ++mask) {
            s_Width = path == 1 ? 9u : 1919u;
            s_Height = path == 1 ? 7u : 1079u;
            s_FlareVisibility.available = path != 2;
            s_FlareVisibility.values[0] = "stale-previous-view";
            isProcedural = mode != 0;
            simulatedWorldWeather = mode == 2 ? 256u : mode == 3 ? 768u : 0u;
            shelterExposure = mode >= 2 ? 0.0f : 1.0f;
            const auto bit = [&](UINT n) { return bool(mask & (1u << n)); };
            bool dual = bit(0), lens = bit(1);
            quality = {true, lens, bit(5), bit(4), bit(6), bit(7)};
            quality.RainIntensity = bit(2) ? .4f : 0;
            quality.SnowFall = bit(3) ? .3f : 0;
            proceduralRain = bit(2) ? .7f : 0;
            proceduralSnow = bit(3) ? .6f : 0;
            proceduralWind = -.4f;
            if (isProcedural) { quality.RainIntensity = bit(2) ? 0 : .4f; quality.SnowFall = bit(3) ? 0 : .3f; }
            ID3D12GraphicsCommandList cmd{};
            cmd.flags = (!bit(4) && !bit(6) && !simulatedWorldWeather) ? mask & ~128u : mask;
            if (mode >= 2) cmd.flags &= ~(4u | 8u);
            cmd.flags |= simulatedWorldWeather;
            auto* result = ExecuteBloom(&cmd, 0, &scene, &depth, dual, true);
            // Reference graph: all N downsample passes followed by all N-1 upsample passes.
            std::array<std::string,8> d;
            for (UINT m = 0; m < levels; ++m) d[m] = "D" + (m ? d[m-1] : "S");
            std::string b = d[levels-1];
            for (int m = int(levels)-2; m >= 0; --m) b = "U(" + d[m] + "," + b + ")";
            assert(result->values[0] == "S:" + (dual ? b : "-") + ":" + (lens ? d[std::min(2u,levels-1)] : "-"));
            assert(cmd.combine == 1 && cmd.up == (dual ? levels-1 : 0));
            assert(cmd.down == (dual ? levels : lens ? std::min(3u,levels) : 0));
            assert(cloud.states[0] == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            for (auto* tex : {&s_BloomDown,&s_BloomUp,&s_PostA,&s_PostB})
                for (UINT m=0; m < tex->mips; ++m) assert(tex->states[m] == kRead);
            assert(cmd.vis == ((cmd.flags & 80u) && path == 0 ? 1u : 0u));
            assert(s_FlareVisibility.states[0] == kRead);
            ++count;
        }
    }
    std::printf("Bloom command recorder: %u flag/mip combinations; dependency graph and resource states match.\n",count);
}
