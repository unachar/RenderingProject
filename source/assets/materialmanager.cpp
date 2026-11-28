#include "pch.h"
#include "neuralmaterial.h"
#include "materialmanager.h"
#include "editorvisibility.h"
#include "assetthumbnailmanager.h"
#include "texturemanager.h"
#include "noiseasset.h"
#include <cstring>
#include "modelmanager.h"
#include "world.h"
#include "materialsystem.h"
#include "graphicslog.h"
#include "gpuscene/gpuscenechanges.h"
#include <json/json.h>
#include <fstream>
#include <chrono>
#include "materialgraph.h"
#include "materialgraphcompiler.h"
#include "materialgraphshader.h"
#include "frameconstants.h"

namespace
{
    unordered_map<AssetHandle, unique_ptr<MaterialRuntime>> runtimes;
    AssetRegistry registry;
    bool sceneHasAssets = false;

    // 直前に引いたランタイムを覚えておく（同じマテリアルを続けて引くことが多い描画ループ向け）。
    // ランタイムは unique_ptr で保持され、Shutdown 以外では消えない。Shutdown で世代を進めて無効化する。
    uint32_t runtimeCacheGeneration = 1;
    struct LastRuntimeLookup
    {
        AssetHandle Handle = 0;
        MaterialRuntime* Runtime = nullptr;
        uint32_t Generation = 0;
    };
    thread_local LastRuntimeLookup lastRuntimeLookup;

    // 描画時評価で最後に使われたフレーム（UpdateGraphPrograms のフレーム番号）。時刻の更新対象を絞るのに使う。
    uint64_t graphFrame = 1;
    constexpr uint64_t kGraphIdleFrames = 30;
}

bool SceneHasMaterialAssets()
{
    return sceneHasAssets;
}

AssetRegistry& MaterialManager::Registry()
{
    return registry;
}

void MaterialManager::Init()
{
    Refresh();
}

void MaterialManager::Shutdown()
{
    runtimes.clear();
    ++runtimeCacheGeneration;
    sceneHasAssets = false;
}

void MaterialManager::PrepareStartupAssets()
{
    // Decode independent textures concurrently and submit their uploads as one batch.
    const auto handles = registry.HandlesOfType(AssetType::Material);
    {
        TextureManager::ScopedBatch batch;
        for (const auto handle : handles)
        {
            GetRuntime(handle);
        }
        UpdateGraphPrograms();
    }
    WriteGraphicsLog("Startup materials: prepared %zu materials and their texture dependencies\n", handles.size());
}

void MaterialManager::Refresh()
{
    string error;
    const bool refreshed = registry.Refresh(error);
    WriteGraphicsLog("Asset registry: root=%s, refreshed=%d\n", registry.Root().generic_string().c_str(), refreshed);
    if (!error.empty())
    {
        WriteGraphicsLog("Asset registry: %s\n", error.c_str());
    }
    for (auto& [handle, runtime] : runtimes)
    {
        const bool missing = registry.Resolve(handle).empty();
        if (missing != runtime->Missing)
        {
            runtime->Missing = missing;
            if (missing)
            {
                runtime->Error = "Missing material: " + FormatAssetHandle(handle);
                UpdateBinding(*runtime, MaterialAssetData{});
            }
            else
            {
                Revert(handle);
            }
        }
        // テクスチャの削除や移動では、保存済み GUID を変更せずにバインドを更新する。
        if (!missing)
        {
            UpdateBinding(*runtime, runtime->Editing);
        }
    }
}

MaterialRuntime& MaterialManager::GetRuntime(AssetHandle handle)
{
    if (lastRuntimeLookup.Runtime && lastRuntimeLookup.Handle == handle &&
        lastRuntimeLookup.Generation == runtimeCacheGeneration)
    {
        return *lastRuntimeLookup.Runtime;
    }
    const auto found = runtimes.find(handle);
    if (found != runtimes.end())
    {
        lastRuntimeLookup = {handle, found->second.get(), runtimeCacheGeneration};
        return *found->second;
    }
    auto runtime = make_unique<MaterialRuntime>();
    runtime->Handle = handle;
    const auto path = registry.Resolve(handle);
    if (handle != 0 && !path.empty() && registry.TypeOf(handle) == AssetType::Material)
    {
        MaterialSerializer::Load(path, runtime->Saved, runtime->Error);
    }
    else if (handle != 0)
    {
        runtime->Missing = true;
        runtime->Error = "Missing material: " + FormatAssetHandle(handle);
    }
    runtime->Editing = runtime->Saved;
    UpdateBinding(*runtime, runtime->Editing);
    auto& result = *runtime;
    runtimes.emplace(handle, move(runtime));
    return result;
}

const MaterialRuntime* MaterialManager::FindRuntime(AssetHandle handle)
{
    if (lastRuntimeLookup.Runtime && lastRuntimeLookup.Handle == handle &&
        lastRuntimeLookup.Generation == runtimeCacheGeneration)
    {
        return lastRuntimeLookup.Runtime;
    }
    const auto found = runtimes.find(handle);
    if (found == runtimes.end())
    {
        return nullptr;
    }
    lastRuntimeLookup = {handle, found->second.get(), runtimeCacheGeneration};
    return found->second.get();
}

MaterialComponent MaterialManager::BuildPreviewBinding(
    const MaterialAssetData& material, const array<int, static_cast<size_t>(MaterialTextureSlot::Count)>& descriptors)
{
    MaterialComponent binding;
    binding.ShaderClassMode = MaterialMode::Manual;
    binding.ShaderClass = ShaderClass::PBR;
    switch (material.ToonShading)
    {
        case 1:
            binding.ShaderClass = ShaderClass::Toon;
            break;
        case 2:
            binding.ShaderClass = ShaderClass::Hair;
            break;
        case 3:
            binding.ShaderClass = ShaderClass::Cloth;
            break;
        case 4:
            binding.ShaderClass = ShaderClass::Skin;
            break;
    }
    binding.ShadowThreshold = material.ToonShadowThreshold;
    binding.ShadowSoftness = material.ToonShadowSoftness;
    binding.ShadowStrength = material.ToonShadowStrength;
    for (auto& part : binding.PartParams)
    {
        part.ShadowThreshold = material.ToonShadowThreshold;
        part.ShadowSoftness = material.ToonShadowSoftness;
        part.ShadowStrength = material.ToonShadowStrength;
    }
    binding.BaseColor = XMFLOAT4(material.BaseColor.data());
    binding.Metallic = material.Metallic;
    binding.Roughness = material.Roughness;
    binding.ParallaxDepth = material.ParallaxDepth;
    binding.ParallaxSteps = material.ParallaxSteps;
    binding.NormalScale = material.NormalScale;
    binding.AOStrength = material.AOStrength;
    binding.EmissiveColor = XMFLOAT3(material.EmissiveColor.data());
    binding.EmissiveIntensity = material.EmissiveIntensity;
    // 旧アセットが Opaque を保存していても、光学的な透過があれば透明描画経路を選ぶ。
    // アルファ値は独立した被覆率として扱う。
    const bool opticalTransmission = material.Transmission > 0.0f;
    binding.AssetSurface = opticalTransmission ? MaterialSurface::Transparent : material.Surface;
    binding.IsTransparent = binding.AssetSurface == MaterialSurface::Transparent;
    binding.AssetCull = material.Cull;
    binding.AssetDepthWrite = binding.IsTransparent ? false : material.DepthWrite;
    binding.AlphaCutoff = material.AlphaCutoff;
    binding.ShadowMode = material.ShadowMode;
    binding.ShadowCutoff = material.ShadowCutoff;
    binding.IOR = material.IOR;
    binding.Transmission = material.Transmission;
    binding.TransmissionRoughness = material.TransmissionRoughness;
    const float dielectric = (material.IOR - 1.0f) / (material.IOR + 1.0f);
    binding.Fresnel = dielectric * dielectric;
    binding.Thickness = material.Thickness;
    binding.ShadingModel = material.ShadingModel;
    binding.ShadingStrength = material.ShadingStrength;
    binding.AbsorptionCoefficient = {material.AbsorptionCoefficient[0], material.AbsorptionCoefficient[1],
                                     material.AbsorptionCoefficient[2]};
    binding.DoubleSided = material.Cull == MaterialCull::None;
    binding.BaseSaturation = 1.0f;
    binding.TextureID = descriptors[0];
    binding.UseTexture = binding.TextureID >= 0;
    binding.NormalMapID = descriptors[1];
    binding.MetallicRoughnessID = descriptors[2];
    binding.AOTextureID = descriptors[3];
    binding.EmissiveTextureID = descriptors[4];
    binding.HeightTextureID = descriptors[5];
    return binding;
}

std::vector<ID3D12Resource*> MaterialManager::DisplacementTextures()
{
    std::vector<ID3D12Resource*> result;
    for (const auto& [handle, runtime] : runtimes)
    {
        if (runtime->Editing.DisplacementScale == 0 || runtime->DisplacementTextureDescriptor < 0)
        {
            continue;
        }
        const auto texture = TextureManager::GetTextureResource(runtime->DisplacementTextureDescriptor);
        if (texture && std::find(result.begin(), result.end(), texture.Get()) == result.end())
        {
            result.push_back(texture.Get());
        }
    }
    return result;
}

void MaterialManager::UpdateBinding(MaterialRuntime& runtime, const MaterialAssetData& material, bool revalidatePaths)
{
    array<int, static_cast<size_t>(MaterialTextureSlot::Count)> descriptors;
    descriptors.fill(-1);
    string sourceError;
    const auto noise = runtime.NoiseSources.Update(registry, material, sourceError);
    for (size_t slot = 0; slot < descriptors.size(); ++slot)
    {
        // 編集（値の変更）では、すでに解決済みのテクスチャのパスを引き直さない。
        // ファイルの移動・削除は Refresh（revalidatePaths = true）が検出する。
        if (!revalidatePaths && material.Textures[slot] != 0 && runtime.BoundData.Textures[slot] == material.Textures[slot] &&
            !runtime.TexturePaths[slot].empty() && runtime.TextureDescriptors[slot] >= 0)
        {
            descriptors[slot] = runtime.TextureDescriptors[slot];
            continue;
        }
        const auto path = registry.Resolve(material.Textures[slot]);
        if (!path.empty() && registry.TypeOf(material.Textures[slot]) == AssetType::Texture)
        {
            const auto previousHandle = runtime.BoundData.Textures[slot];
            const auto previousPath = runtime.TexturePaths[slot];
            if (previousHandle == material.Textures[slot] && previousPath == path &&
                runtime.TextureDescriptors[slot] >= 0)
            {
                descriptors[slot] = runtime.TextureDescriptors[slot];
            }
            else if (slot == static_cast<size_t>(MaterialTextureSlot::Normal))
            {
                descriptors[slot] = TextureManager::LoadNormalTexture(path.generic_string().c_str());
            }
            else
            {
                // シェーダーが参照するチャンネルに合わせて BC 形式を選ぶ。
                // MetallicRoughness は .rg（BC5）、AO と高さは .r（BC4）、ベースカラーとエミッシブは BC7。
                TextureUsage usage = TextureUsage::Color;
                if (slot == static_cast<size_t>(MaterialTextureSlot::MetallicRoughness))
                {
                    usage = TextureUsage::TwoChannel;
                }
                else if (slot == static_cast<size_t>(MaterialTextureSlot::AO) ||
                         slot == static_cast<size_t>(MaterialTextureSlot::Height))
                {
                    usage = TextureUsage::SingleChannel;
                }
                descriptors[slot] = TextureManager::LoadTexture(path, usage);
            }
            runtime.TexturePaths[slot] = path;
        }
        else
        {
            runtime.TexturePaths[slot].clear();
        }
    }
    const bool displacementResolved = !revalidatePaths && material.DisplacementMap != 0 &&
                                      runtime.BoundData.DisplacementMap == material.DisplacementMap &&
                                      !runtime.DisplacementTexturePath.empty() && runtime.DisplacementTextureDescriptor >= 0;
    const auto displacementPath = displacementResolved ? runtime.DisplacementTexturePath
                                                        : registry.Resolve(material.DisplacementMap);
    if (displacementResolved)
    {
        // 解決済み：そのまま使う
    }
    else if (displacementPath.empty() || registry.TypeOf(material.DisplacementMap) != AssetType::Texture)
    {
        runtime.DisplacementTextureDescriptor = -1;
        runtime.DisplacementTexturePath.clear();
    }
    else if (runtime.BoundData.DisplacementMap != material.DisplacementMap ||
             runtime.DisplacementTexturePath != displacementPath || runtime.DisplacementTextureDescriptor < 0)
    {
        runtime.DisplacementTextureDescriptor = TextureManager::LoadTexture(displacementPath, TextureUsage::SingleChannel);
        runtime.DisplacementTexturePath = displacementPath;
    }
    auto binding = BuildPreviewBinding(material, descriptors);
    binding.RuntimeHandle = runtime.Handle;
    binding.GraphProgramID = runtime.GraphPublished ? runtime.GraphProgramSrv : -1;
    binding.Noise = noise;
    runtime.SourceError = sourceError;
    // リビジョン変更時は、共有マテリアルレコードとそのフレーム定数バッファだけを無効化する。
    if (runtime.Revision == 0 || runtime.Binding.BaseColor.x != binding.BaseColor.x || runtime.BoundData != material ||
        runtime.TextureDescriptors != descriptors ||
        std::memcmp(runtime.Binding.Noise.data(), noise.data(), sizeof(noise)) != 0)
    {
        if (runtime.Revision == 0 || runtime.BoundData.ToonShading != material.ToonShading ||
            runtime.BoundData.Cull != material.Cull || runtime.BoundData.Surface != material.Surface ||
            runtime.BoundData.DepthWrite != material.DepthWrite ||
            runtime.Binding.IsTransparent != binding.IsTransparent ||
            (material.Surface == MaterialSurface::Masked && (runtime.BoundData.AlphaCutoff != material.AlphaCutoff ||
                                                             runtime.BoundData.BaseColor[3] != material.BaseColor[3] ||
                                                             runtime.BoundData.Textures[0] != material.Textures[0] ||
                                                             runtime.TextureDescriptors[0] != descriptors[0])))
        {
            ++runtime.PipelineRevision;
        }
        runtime.Binding = move(binding);
        runtime.BoundData = material;
        runtime.TextureDescriptors = descriptors;
        ++runtime.Revision;
    }
}

// ---------------------------------------------------------------------------------------------
// マテリアルグラフの描画時評価
// ---------------------------------------------------------------------------------------------
namespace
{
    void DisableDetailProgram(MaterialRuntime& runtime)
    {
        if (runtime.DetailProgramPublished)
        {
            ++runtime.Revision; // マテリアルの GPU 記録（RealtimeDetailProgram）を作り直す
        }
        runtime.DetailProgramActive = false;
        runtime.DetailProgramPublished = false;
        runtime.DetailProgramHash = 0;
    }

    // 超解像のリアルタイム計算：Material Output の Displacement に繋いだ式だけを VM プログラムにする。
    // エディターのディスプレイスメントのベイク（PrepareHeightNode）と同じく、グラフのコピーに Convert To Texture を
    // 足して式を繋ぎ、そのノードを対象にコンパイルする（焼いた高さマップと同じ値が出る）
    void UpdateDetailProgram(MaterialRuntime& runtime, const MaterialGraph& graph, uint64_t frame)
    {
        runtime.DetailProgramStatus.clear();
        if (!graph.Settings.RealtimeDetail)
        {
            DisableDetailProgram(runtime);
            return;
        }
        const auto fail = [&](const std::string& message) {
            runtime.DetailProgramStatus = message;
            DisableDetailProgram(runtime);
        };
        MaterialGraph expanded;
        const MaterialGraph* source = &graph;
        if (graph.NeedsExpansion())
        {
            std::string error;
            if (!graph.Expand(expanded, error) || !expanded.Validate(error))
            {
                fail(error);
                return;
            }
            source = &expanded;
        }
        const size_t displacementPin = static_cast<size_t>(MaterialOutputPin::Displacement);
        const MaterialGraphLink* link = nullptr;
        for (const auto& node : source->Nodes)
        {
            if (node.Kind == MaterialNodeKind::Output && displacementPin < node.InputPins.size())
            {
                link = source->InputLink(node.InputPins[displacementPin]);
                break;
            }
        }
        const auto* expression = link ? source->FindPinNode(link->SourcePin) : nullptr;
        if (!expression || expression->Kind == MaterialNodeKind::DisplacementMapping)
        {
            fail("超解像のリアルタイム計算：Displacement に Noise などの式を接続してください（高さマップの直結は対象外）");
            return;
        }
        if (source->UsesCustomHlsl(expression->Id))
        {
            fail("超解像のリアルタイム計算：CustomHLSL を含む式は対象外です");
            return;
        }
        MaterialGraph heightGraph = *source;
        const uint64_t target = heightGraph.AddNode(MaterialNodeKind::ConvertToTexture, 0.0f, 0.0f);
        auto* targetNode = heightGraph.FindNode(target);
        std::string connectError;
        if (!targetNode || targetNode->InputPins.empty() ||
            !heightGraph.Connect(link->SourcePin, targetNode->InputPins[0], connectError))
        {
            fail(connectError.empty() ? "超解像のリアルタイム計算：高さの式を接続できません" : connectError);
            return;
        }
        targetNode->Texture = 0;
        MaterialGraphVm::Options options;
        options.TargetNode = target;
        const auto program = MaterialGraphVm::Compile(heightGraph, &MaterialManager::ResolveGraphTexture, options);
        if (!program.Success)
        {
            fail(program.Error);
            return;
        }
        if (runtime.DetailProgramActive && runtime.DetailProgramHash == program.Hash)
        {
            return;
        }
        if (runtime.DetailProgramSrv < 0)
        {
            runtime.DetailProgramSrv =
                TextureManager::CreateDataTexture("MaterialDetailProgram", MaterialGraphVm::kMaxTexels);
            if (runtime.DetailProgramSrv < 0)
            {
                fail("超解像のリアルタイム計算：プログラム用のテクスチャを作れません（テクスチャ表が一杯です）");
                return;
            }
        }
        // 時刻（header.x）はベイク時刻にする（焼いた高さマップと同じ値）
        auto texels = program.Texels;
        if (!texels.empty())
        {
            texels[0][0] = graph.Settings.BakeTime;
        }
        TextureManager::UpdateDataTexture(runtime.DetailProgramSrv, 0, std::move(texels));
        runtime.DetailProgramHash = program.Hash;
        runtime.DetailProgramPendingFrame = frame;
        runtime.DetailProgramActive = true;
        // 公開（DetailProgramPublished）は、書き込みが GPU に届いてから UpdateGraphPrograms が行う。
        // 既に公開済みなら、届くまでの数フレームは前のプログラムのまま
    }

    void DisableGraphProgram(MaterialRuntime& runtime)
    {
        runtime.GraphActive = false;
        runtime.GraphProgramHash = 0;
        runtime.GraphSpecializationKey = 0;
        runtime.GraphPendingSpecializationKey = 0;
        runtime.GraphValueKey = 0;
        runtime.GraphValuesStable = false;
        runtime.GraphTexels.clear();
        runtime.GraphOpacityTexels.clear();
        runtime.GraphOpacityHash = 0;
        runtime.GraphUsesView = false;
        runtime.GraphEmissionUsesView = false;
        runtime.GraphEmissionUsesTime = false;
        runtime.GraphEmissionHash = 0;
        runtime.GraphEmissive = false;
        if (runtime.GraphPublished)
        {
            runtime.GraphPublished = false;
            runtime.Binding.GraphProgramID = -1;
            ++runtime.Revision; // マテリアル定数（AssetTextures.w）を作り直す
        }
    }
}

void MaterialManager::SetGraphProgram(AssetHandle handle, const MaterialGraph* graph)
{
    if (handle == 0)
    {
        return;
    }
    auto& runtime = GetRuntime(handle);
    runtime.GraphChecked = true;
    if (!graph)
    {
        runtime.GraphStatus.clear();
        DisableGraphProgram(runtime);
        DisableDetailProgram(runtime);
        return;
    }
    std::string validationError;
    if (!graph->Validate(validationError))
    {
        runtime.GraphStatus = validationError;
        DisableGraphProgram(runtime);
        DisableDetailProgram(runtime);
        return;
    }
    // 超解像のリアルタイム計算は、描画時評価（RuntimeEvaluation）の有無と関係なく作る。
    // 式の評価には VM のインタープリターが要るので、使うマテリアルは専用シェーダー（MaterialGraphSpecialization）にしない。
    // オン / オフが切り替わったら、描画時評価のプログラムを登録し直す（専用化の有無を反映する）
    const bool hadDetailProgram = runtime.DetailProgramActive;
    UpdateDetailProgram(runtime, *graph, graphFrame);
    if (hadDetailProgram != runtime.DetailProgramActive)
    {
        runtime.GraphProgramHash = 0;
        runtime.GraphSpecializationKey = 0;
        runtime.GraphPendingSpecializationKey = 0;
        runtime.GraphValueKey = 0;
        runtime.GraphValuesStable = false;
    }
    auto material = runtime.Editing;
    graph->ApplyShading(material);
    if (material != runtime.Editing)
    {
        SetEditing(handle, material);
    }
    if (!graph->Settings.RuntimeEvaluation)
    {
        runtime.GraphStatus = "描画時評価はオフです（ベイクした値を使います）";
        DisableGraphProgram(runtime);
        return;
    }
    if (graph->UsesCustomHlsl())
    {
        runtime.GraphStatus = "CustomHLSL は GPU でベイクしたテクスチャを使用します";
        DisableGraphProgram(runtime);
        return;
    }
    // 検証は済んでいる。関数ノードの展開も1回だけ行い、通常用と発光用の2回のコンパイルで共有する。
    MaterialGraph expandedGraph;
    const MaterialGraph* source = graph;
    if (graph->NeedsExpansion())
    {
        std::string expandError;
        if (!graph->Expand(expandedGraph, expandError) || !expandedGraph.Validate(expandError))
        {
            runtime.GraphStatus = expandError;
            DisableGraphProgram(runtime);
            return;
        }
        source = &expandedGraph;
    }
    MaterialGraphVm::Options compileOptions;
    compileOptions.AlreadyValidated = true;
    // 描画のシェーダーが読む出力（Out0 / Out1）だけをコンパイルする。Height / Normal Intensity / Transmission（Out2）は
    // ベイクとプレビュー用で、描画では使わない。Opacity Mask は Masked のときだけ読まれる（それ以外は不透明度の式を評価しない）。
    auto pinBit = [](MaterialOutputPin pin) {
        return 1u << static_cast<uint32_t>(pin);
    };
    compileOptions.PinMask = pinBit(MaterialOutputPin::BaseColor) | pinBit(MaterialOutputPin::Metallic) |
                             pinBit(MaterialOutputPin::Roughness) | pinBit(MaterialOutputPin::Normal) |
                             pinBit(MaterialOutputPin::Emissive) | pinBit(MaterialOutputPin::Opacity) |
                             pinBit(MaterialOutputPin::AO);
    if (material.Surface == MaterialSurface::Masked)
    {
        compileOptions.PinMask |= pinBit(MaterialOutputPin::OpacityMask);
    }
    const auto program = MaterialGraphVm::Compile(*source, &MaterialManager::ResolveGraphTexture, compileOptions);
    if (!program.Success)
    {
        runtime.GraphStatus = program.Error;
        DisableGraphProgram(runtime);
        return;
    }
    runtime.GraphStatus.clear();
    auto uploadTexels = program.Texels;
    uint64_t neuralHash = 0;
    if (material.Surface != MaterialSurface::Masked && !program.UsesTime && !program.UsesView)
        neuralHash = NeuralMaterial::AppendModel(MaterialManager::Registry().Resolve(handle), *graph, uploadTexels);
    const uint64_t effectiveHash = program.Hash ^ neuralHash;
    if (runtime.GraphActive && runtime.GraphProgramHash == effectiveHash)
    {
        return; // プログラムが同じなら、命令数なども変わらない
    }
    runtime.GraphInstructions = program.Instructions;
    runtime.GraphRegisters = program.Registers;
    // 発光の依存先だけを辿り、表面の色・法線・粗さの命令と更新要因を除く。
    runtime.GraphEmissive = program.Texels.size() > 2 && program.Texels[2][0] >= 0.0f;
    runtime.GraphTexels.clear();
    runtime.GraphUsesView = program.UsesView;
    runtime.GraphEmissionUsesView = false;
    runtime.GraphEmissionUsesTime = false;
    runtime.GraphEmissionHash = 0;
    if (runtime.GraphEmissive && (program.UsesTime || program.UsesView))
    {
        MaterialGraphVm::Options options;
        options.EmissiveOnly = true;
        options.IncludeDefaults = true;
        options.AlreadyValidated = true;
        auto emission = MaterialGraphVm::Compile(*source, &MaterialManager::ResolveGraphTexture, options);
        // 専用プログラムを作れない場合も、従来の評価結果を維持する。
        if (!emission.Success)
        {
            emission = program;
        }
        runtime.GraphTexels = std::move(emission.Texels);
        runtime.GraphEmissionUsesView = emission.UsesView;
        runtime.GraphEmissionUsesTime = emission.UsesTime;
        runtime.GraphEmissionHash = emission.Hash;
    }
    // 出力レジスタ Out1（テクセル 2）の z = Opacity Mask（-1 = 未接続）。MaterialGraphVM.hlsli と同じ並び
    runtime.GraphOpacityTexels.clear();
    runtime.GraphOpacityHash = 0;
    const bool opacityMaskConnected = program.Texels.size() > 2 && program.Texels[2][2] >= 0.0f;
    if (opacityMaskConnected)
    {
        runtime.GraphOpacityTexels = program.Texels;
        runtime.GraphOpacityHash = program.Hash;
    }
    if (runtime.GraphProgramSrv < 0)
    {
        runtime.GraphProgramSrv =
            TextureManager::CreateDataTexture("MaterialGraphProgram", MaterialGraphVm::kMaxTexels);
        if (runtime.GraphProgramSrv < 0)
        {
            runtime.GraphStatus = "プログラム用のテクスチャを作れません（テクスチャ表が一杯です）";
            DisableGraphProgram(runtime);
            return;
        }
    }
    // 専用シェーダー用の構造キーを登録し、照合用テクセルをプログラムの末尾に足してから書き込む
    // 新しいプログラムが GPU に届くまでは専用 PSO を使わない（届いた後で UpdateGraphPrograms が切り替える）。
    // 超解像のリアルタイム計算を使うマテリアルは専用化しない（Key = 0 として扱う）
    MaterialGraphSpecialization::RegisterResult registered;
    if (!neuralHash)
        registered = MaterialGraphSpecialization::Register(uploadTexels, program.InstructionDims);
    if (runtime.DetailProgramActive)
    {
        registered.Key = 0;
        registered.ValueKey = 0;
    }
    if (registered.Key == 0 || registered.Key != runtime.GraphSpecializationKey)
    {
        // 構造が変わった：新しいプログラムが GPU に届いてから切り替える
        runtime.GraphSpecializationKey = 0;
        runtime.GraphPendingSpecializationKey = registered.Key;
        runtime.GraphPendingSpecializationFrame = graphFrame;
    }
    // 構造が同じ（値だけの編集）なら 1 段目の専用 PSO をそのまま使い続ける（値は実行時にテクスチャから読む）
    if (registered.ValueKey != runtime.GraphValueKey)
    {
        runtime.GraphValueKey = registered.ValueKey;
        runtime.GraphValueChangedFrame = graphFrame;
        runtime.GraphValuesStable = false; // 2 段目は値が落ち着いてから
    }
    TextureManager::UpdateDataTexture(runtime.GraphProgramSrv, 0, std::move(uploadTexels));
    runtime.GraphProgramHash = effectiveHash;
    runtime.GraphHeader = program.Texels[0];
    runtime.GraphUsesTime = program.UsesTime;
    runtime.GraphActive = true;
}

float MaterialManager::GraphTime()
{
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
}

bool MaterialManager::GetDynamicEmissionSource(AssetHandle handle, DynamicEmissionSource& source)
{
    const auto* runtime = FindRuntime(handle);
    if (!runtime || !runtime->GraphActive || !runtime->GraphPublished || !runtime->GraphEmissive ||
        runtime->GraphTexels.empty() || !(runtime->GraphUsesView || runtime->GraphUsesTime))
    {
        return false;
    }
    source.Program = &runtime->GraphTexels;
    source.Hash = runtime->GraphEmissionHash;
    source.UsesTime = runtime->GraphEmissionUsesTime;
    source.UsesView = runtime->GraphEmissionUsesView;
    return true;
}

bool MaterialManager::GetDynamicOpacitySource(AssetHandle handle, DynamicOpacitySource& source)
{
    const auto* runtime = FindRuntime(handle);
    if (!runtime || !runtime->GraphActive || !runtime->GraphPublished || runtime->GraphOpacityTexels.empty())
    {
        return false;
    }
    source.Program = &runtime->GraphOpacityTexels;
    source.Hash = runtime->GraphOpacityHash;
    source.UsesTime = runtime->GraphUsesTime;
    return true;
}

void MaterialManager::MarkUsed(MaterialRuntime& runtime)
{
    runtime.GraphLastUsedFrame = graphFrame;
}

void MaterialManager::MarkUsed(AssetHandle handle)
{
    if (handle != 0)
    {
        GetRuntime(handle).GraphLastUsedFrame = graphFrame;
    }
}

void MaterialManager::UpdateGraphPrograms()
{
    ++graphFrame;
    MaterialGraphSpecialization::Update();
    const float time = GraphTime();
    for (auto& [handle, runtimePointer] : runtimes)
    {
        auto& runtime = *runtimePointer;
        if (!runtime.GraphChecked && !runtime.Missing && handle != 0)
        {
            // エディターで開いていないマテリアル：保存済みのグラフ（<マテリアル>.graph.json）を読む
            runtime.GraphChecked = true;
            auto path = registry.Resolve(handle);
            if (!path.empty())
            {
                path += ".graph.json";
                std::error_code error;
                if (std::filesystem::exists(path, error))
                {
                    MaterialGraph graph;
                    string loadError;
                    if (MaterialGraph::Load(path, graph, loadError))
                    {
                        SetGraphProgram(handle, &graph);
                    }
                    else
                    {
                        runtime.GraphStatus = loadError;
                    }
                }
            }
        }
        // 超解像のプログラム：書き込みの要求から 2 フレーム後（GPU へ送られた後）に、マテリアルの GPU 記録へ反映する
        if (runtime.DetailProgramActive && !runtime.DetailProgramPublished &&
            TextureManager::IsDataTextureReady(runtime.DetailProgramSrv) &&
            graphFrame > runtime.DetailProgramPendingFrame + 2)
        {
            runtime.DetailProgramPublished = true;
            ++runtime.Revision;
        }
        if (!runtime.GraphActive || runtime.GraphProgramSrv < 0)
        {
            continue;
        }
        if (!runtime.GraphPublished && TextureManager::IsDataTextureReady(runtime.GraphProgramSrv))
        {
            // プログラムの最初の書き込みが記録された後に、マテリアル定数へ反映する
            runtime.GraphPublished = true;
            runtime.Binding.GraphProgramID = runtime.GraphProgramSrv;
            runtime.GraphLastUsedFrame = graphFrame; // 公開直後は使用中とみなす
            ++runtime.Revision;
        }
        // 専用 PSO への切り替え：書き込みの要求から 2 フレーム後（書き込みはそのフレームの記録で GPU へ送られる）
        if (runtime.GraphPublished && runtime.GraphPendingSpecializationKey != 0 &&
            graphFrame > runtime.GraphPendingSpecializationFrame + 2)
        {
            runtime.GraphSpecializationKey = runtime.GraphPendingSpecializationKey;
            runtime.GraphPendingSpecializationKey = 0;
        }
        // 2 段目（値も定数）：最後の値の変更から約 1 秒（60 フレーム）経ったら使う（ドラッグ中に作り直し続けない）
        runtime.GraphValuesStable = runtime.GraphValueKey != 0 && runtime.GraphSpecializationKey != 0 &&
                                    graphFrame > runtime.GraphValueChangedFrame + 60;
        // 時刻の書き込みは、最近描画で使われたマテリアルだけに行う（未使用マテリアルのコピーを毎フレーム記録しない）。
        if (runtime.GraphUsesTime && graphFrame <= runtime.GraphLastUsedFrame + kGraphIdleFrames)
        {
            auto header = runtime.GraphHeader;
            header[0] = time;
            TextureManager::UpdateDataTexture(runtime.GraphProgramSrv, 0, {header});
        }
    }
}

int MaterialManager::ResolveGraphTexture(AssetHandle texture, MaterialSamplerType sampler)
{
    const auto path = registry.Resolve(texture);
    if (path.empty() || registry.TypeOf(texture) != AssetType::Texture)
    {
        return -1;
    }
    // エンジンのベースカラーと同じく、格納値をそのまま読む（Normal は法線マップとして読み込む）
    const int srv = sampler == MaterialSamplerType::Normal
                        ? TextureManager::LoadNormalTexture(path.generic_string().c_str())
                        : TextureManager::LoadTexture(path, TextureUsage::Color);
    const int index = srv - static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX);
    return index >= 0 && index < 512 ? index : -1;
}

uint32_t MaterialManager::SpecializationFeatures(const MaterialRuntime& runtime)
{
    const auto& material = runtime.Binding;
    const auto textured = [](int descriptor) {
        return descriptor >= static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX);
    };
    uint32_t features = 0;
    features |= material.ParallaxDepth > 0.0f ? 1u : 0u;              // POM（高さの有無はシェーダーが判定）
    features |= material.Noise[0].Width != 0 ? 2u : 0u;              // 色ノイズ
    features |= material.Noise[1].Width != 0 ? 4u : 0u;              // 法線ノイズ
    features |= textured(material.MetallicRoughnessID) ? 8u : 0u;
    features |= textured(material.AOTextureID) ? 16u : 0u;
    features |= textured(material.EmissiveTextureID) ? 32u : 0u;
    features |= runtime.DisplacementTextureDescriptor >= 0 && runtime.Editing.DisplacementScale != 0 ? 64u : 0u;
    features |= material.DoubleSided ? 128u : 0u;                     // 1 = 裏面の discard が起きない
    features |= (std::min)(static_cast<uint32_t>(material.AssetSurface), 3u) << 8u;
    features |= material.Noise[2].Width != 0 ? 1024u : 0u;              // 高さがノイズ（POM）
    features |= MaterialGraphSpecialization::GetSettings().NoiseLod ? 2048u : 0u;
    return features;
}

void MaterialManager::CollectSpecializedGraphs(std::vector<SpecializedGraph>& graphs)
{
    graphs.clear();
    if (!MaterialGraphSpecialization::GetSettings().Enabled)
    {
        return;
    }
    for (const auto& [handle, runtimePointer] : runtimes)
    {
        const auto& runtime = *runtimePointer;
        if (!runtime.GraphActive || !runtime.GraphPublished || runtime.GraphSpecializationKey == 0 ||
            runtime.GraphProgramSrv < static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX))
        {
            continue;
        }
        const uint32_t offset =
            static_cast<uint32_t>(runtime.GraphProgramSrv) - FrameConstants::g_kTEXTURE_SRV_START_INDEX;
        if (offset >= 512u)
        {
            continue;
        }
        graphs.push_back({handle, offset + 1u, runtime.GraphSpecializationKey, runtime.GraphValueKey,
                          runtime.GraphValuesStable, SpecializationFeatures(runtime)});
    }
}

bool MaterialManager::IsGraphProgramActive(AssetHandle handle)
{
    const auto* runtime = FindRuntime(handle);
    return runtime && runtime->GraphActive;
}

AssetHandle MaterialManager::SlotHandle(const MaterialComponent& material, size_t slot)
{
    if (slot >= material.MaterialSlots.size())
    {
        return 0;
    }
    return material.MaterialSlots[slot];
}

const MaterialComponent& MaterialManager::Resolve(const MaterialComponent& legacy, size_t slot)
{
    const auto handle = SlotHandle(legacy, slot);
    if (handle == 0)
    {
        return legacy;
    }
    return GetRuntime(handle).Binding;
}

bool MaterialManager::SetEditing(AssetHandle handle, const MaterialAssetData& editing)
{
    auto& runtime = GetRuntime(handle);
    if (!MaterialSerializer::Validate(editing, runtime.Error) || runtime.Missing)
    {
        return false;
    }
    UpdateBinding(runtime, editing, false);
    runtime.Editing = editing;
    runtime.Dirty = runtime.Editing != runtime.Saved;
    AssetThumbnailManager::MarkDirty(handle);
    return true;
}

bool MaterialManager::Save(AssetHandle handle)
{
    auto& runtime = GetRuntime(handle);
    const auto path = registry.Resolve(handle);
    if (path.empty())
    {
        runtime.Error = "Cannot save a missing material";
        return false;
    }
    if (!MaterialSerializer::Save(path, runtime.Editing, runtime.Error))
    {
        return false;
    }
    runtime.Saved = runtime.Editing;
    runtime.Dirty = false;
    AssetThumbnailManager::MarkDirty(handle);
    return true;
}

bool MaterialManager::Revert(AssetHandle handle)
{
    auto& runtime = GetRuntime(handle);
    MaterialAssetData loaded;
    if (!MaterialSerializer::Load(registry.Resolve(handle), loaded, runtime.Error))
    {
        return false;
    }
    runtime.Saved = loaded;
    runtime.Missing = false;
    return SetEditing(handle, loaded);
}

bool MaterialManager::IsRenderable(EntityID entity)
{
    return ::Registry::IsAlive(entity) && ComponentManager::HasComponent<MaterialComponent>(entity) &&
           (ComponentManager::HasComponent<StaticModelComponent>(entity) ||
            ComponentManager::HasComponent<AnimationModelComponent>(entity) ||
            ComponentManager::HasComponent<MeshComponent>(entity) ||
            (ComponentManager::HasComponent<SpriteComponent>(entity) &&
             ComponentManager::GetComponentUnchecked<SpriteComponent>(entity).Is3D));
}

void MaterialManager::Discard(AssetHandle handle)
{
    auto& runtime = GetRuntime(handle);
    runtime.Editing = runtime.Saved;
    runtime.Dirty = false;
    if (!runtime.Missing)
    {
        UpdateBinding(runtime, runtime.Saved, false);
    }
}

bool MaterialManager::HasSurfaceForPass(EntityID entity, bool transparent)
{
    if (EditorVisibility::IsHidden(entity))
    {
        return false; // #5 アウトライナーで非表示
    }
    if (!ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        return !transparent;
    }
    const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    const auto count = max<size_t>(1, SlotCount(entity));
    for (size_t slot = 0; slot < count; ++slot)
    {
        if (MaterialSystem::IsTransparentMaterial(Resolve(source, slot)) == transparent)
        {
            return true;
        }
    }
    return false;
}

size_t MaterialManager::SlotCount(EntityID entity)
{
    if (!IsRenderable(entity))
    {
        return 0;
    }
    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto* model =
            ModelManager::GetStaticModel(ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId);
        if (model)
        {
            return model->GetMeshCount();
        }
    }
    if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        const auto* model = ModelManager::GetAnimModel(
            ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).ModelId);
        if (model)
        {
            return model->GetMeshCount();
        }
    }
    return 1;
}

bool MaterialManager::Assign(EntityID entity, size_t slot, AssetHandle handle)
{
    if (!IsRenderable(entity) || slot >= SlotCount(entity) ||
        (handle != 0 && registry.TypeOf(handle) != AssetType::Material))
    {
        return false;
    }
    auto& component = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    component.MaterialSlots.resize(SlotCount(entity));
    component.MaterialSlots[slot] = handle;
    if (all_of(component.MaterialSlots.begin(), component.MaterialSlots.end(), [](AssetHandle assigned) {
            return assigned == 0;
        }))
    {
        component.MaterialSlots.clear();
    }
    NotifyAssignmentsChanged();
    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
    return true;
}

void MaterialManager::NotifyAssignmentsChanged()
{
    sceneHasAssets = false;
    for (EntityID entity : World::GetView<MaterialComponent>())
    {
        const auto& slots = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).MaterialSlots;
        if (any_of(slots.begin(), slots.end(), [](AssetHandle handle) {
                return handle != 0;
            }))
        {
            sceneHasAssets = true;
            return;
        }
    }
}
