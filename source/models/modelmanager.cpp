#include "pch.h"
#include "modelmanager.h"
#include "deferredresourcelifetime.h"
#include "graphicsdevice.h"
#include "texturemanager.h"
#include "materialmanager.h"
#include "world.h"
#include "componentmanager.h"
#include "gpuscene/gpuscenechanges.h"
#include "meshlets/meshletmanager.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "meshshader/meshshaderrenderer.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "staticmeshbake.h"
#include "modelimportutils.h"
#include "renderprofiler.h"
#include <chrono>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <future>
#include <string_view>
#include <unordered_set>

namespace
{
    struct SourceWatch
    {
        std::filesystem::file_time_type Source{}, Settings{}, Lod{};
        bool Convert = true;
        bool operator==(const SourceWatch&) const = default;
    };

    std::unordered_map<int, SourceWatch> sourceWatches;

    struct SourceScanEntry
    {
        int ModelId;
        std::string Path;
        SourceWatch Previous;
        std::vector<StaticModelResource::SourceDependencyStamp> Dependencies;
        bool RequiresOriginal;
    };

    struct SourceChange
    {
        int ModelId;
        SourceWatch Previous;
        SourceWatch Current;
        bool DependenciesChanged;
    };

    std::future<std::vector<SourceChange>> sourceScan;
    std::vector<SourceChange> pendingSourceChanges;
    std::chrono::steady_clock::time_point nextSourceScan;

    struct RetiredModel
    {
        uint64_t Fence = 0;
        std::unique_ptr<StaticModelResource> Model;
    };

    std::vector<RetiredModel> retiredModels;
    DeferredResourceLifetime<AnimationModelResource> animationLifetime([] {
        return GraphicsDevice::GetPendingSubmissionFence();
    });

    std::filesystem::file_time_type Stamp(const std::filesystem::path& path)
    {
        std::error_code ec;
        return std::filesystem::last_write_time(path, ec);
    }

    SourceWatch Watch(const std::string& path, bool convert)
    {
        return {Stamp(std::filesystem::u8path(path)), Stamp(std::filesystem::u8path(path + ".vgsettings")),
                Stamp(std::filesystem::u8path(path + ".lod")), convert};
    }

    std::vector<SourceChange> ScanSources(const std::vector<SourceScanEntry>& entries)
    {
        std::vector<SourceChange> changes;
        for (const auto& entry : entries)
        {
            const auto current = Watch(entry.Path, entry.Previous.Convert);
            const bool dependenciesChanged = std::any_of(entry.Dependencies.begin(), entry.Dependencies.end(),
                                                          [](const auto& dependency) {
                return Stamp(dependency.first) != dependency.second;
            });
            if (current != entry.Previous || dependenciesChanged || entry.RequiresOriginal)
            {
                changes.push_back({entry.ModelId, entry.Previous, current, dependenciesChanged});
            }
        }
        return changes;
    }
}

vector<unique_ptr<AnimationModelResource>> ModelManager::m_AnimModels;
vector<unique_ptr<StaticModelResource>> ModelManager::m_StaticModels;
unordered_map<string, int> ModelManager::m_AnimModelCache;
unordered_map<string, int> ModelManager::m_StaticModelCache;
unordered_map<int, weak_ptr<AnimationModelResource>> ModelManager::m_OwnedAnimModels;

string GetLowerExtension(const char* fileName)
{
    if (!fileName)
    {
        return {};
    }
    string extension = filesystem::path(fileName).extension().string();
    transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char character) {
        return static_cast<char>(tolower(character));
    });
    return extension;
}

string MakeModelCacheKey(const char* fileName, bool isConvert)
{
    const char* sourcePath = fileName;
    if (!sourcePath)
    {
        sourcePath = "";
    }
    const char* conversionSuffix = "|raw";
    if (isConvert)
    {
        conversionSuffix = "|convert";
    }
    std::error_code pathError;
    const auto canonicalPath = std::filesystem::weakly_canonical(std::filesystem::u8path(sourcePath), pathError);
    std::string identity = sourcePath;
    if (!pathError)
    {
        const auto encodedPath = canonicalPath.generic_u8string();
        identity.assign(reinterpret_cast<const char*>(encodedPath.data()), encodedPath.size());
    }
    std::transform(identity.begin(), identity.end(), identity.begin(), [](unsigned char letter) {
        return static_cast<char>(std::tolower(letter));
    });
    return identity + conversionSuffix;
}

void ModelManager::PrefetchStaticModels(const vector<pair<string, bool>>& models)
{
    // 同一シーン内の重複はファイルシステムに問い合わせる前に除く。
    // キーは呼び出し中だけ models を参照。変換の有無と最初に出現した順序を保つ。
    std::unordered_set<std::string_view> seenRaw, seenConverted;
    vector<pair<string, bool>> wanted;
    for (const auto& [path, isConvert] : models)
    {
        auto& seen = isConvert ? seenConverted : seenRaw;
        if (path.empty() || !seen.emplace(path).second ||
            !StaticMeshBake::IsSupportedSource(ModelPathFromUtf8(path.c_str())))
        {
            continue;
        }
        if (!m_StaticModelCache.empty() && m_StaticModelCache.contains(MakeModelCacheKey(path.c_str(), isConvert)))
        {
            continue;
        }
        wanted.emplace_back(path, isConvert);
    }
    StaticMeshBake::Prefetch(wanted);
}

void ModelManager::EndStaticModelPrefetch()
{
    StaticMeshBake::DropPrefetched();
}

int ModelManager::LoadAnimModel(const char* fileName, bool isConvert)
{
    string key = MakeModelCacheKey(fileName, isConvert);
    auto it = m_AnimModelCache.find(key);
    if (it != m_AnimModelCache.end())
    {
        return it->second;
    }
    int id = LoadAnimModelDetailed(fileName, isConvert).ModelId;

    if (id >= 0)
    {
        m_AnimModelCache[key] = id;
    }
    return id;
}

int ModelManager::CreateAnimModelInstance(int sourceId)
{
    const auto* source = GetAnimModel(sourceId);
    if (!source) return -1;
    TextureManager::BeginTextureLoading();
    auto instance = make_unique<AnimationModelResource>();
    const bool loaded = instance->LoadPoseInstance(*source, GraphicsDevice::GetDevice());
    TextureManager::EndTextureLoading();
    if (!loaded) return -1;
    const int id = static_cast<int>(m_AnimModels.size());
    m_AnimModels.push_back(move(instance));
    return id;
}

int ModelManager::RegisterAnimModelInstance(unique_ptr<AnimationModelResource> model,
                                            shared_ptr<AnimationModelResource>& owner)
{
    if (!model)
    {
        return -1;
    }
    owner = animationLifetime.Own(move(model));
    const int id = static_cast<int>(m_AnimModels.size());
    m_AnimModels.push_back(nullptr);
    m_OwnedAnimModels[id] = owner;
    return id;
}

void ModelManager::CollectRetiredAnimModels()
{
    animationLifetime.Collect(GraphicsDevice::GetCompletedFence());
    std::erase_if(m_OwnedAnimModels, [](const auto& item) {
        return item.second.expired();
    });
}

int ModelManager::LoadStaticModel(const char* fileName, bool isConvert)
{
    string key = MakeModelCacheKey(fileName, isConvert);
    auto it = m_StaticModelCache.find(key);
    if (it != m_StaticModelCache.end())
    {
        return it->second;
    }
    int id = LoadStaticModelDetailed(fileName, isConvert).ModelId;
    if (id >= 0)
    {
        m_StaticModelCache[key] = id;
    }
    return id;
}

ModelManager::LoadModelResult ModelManager::LoadAnimModelDetailed(const char* fileName, bool isConvert)
{
    LoadModelResult result{};
    auto start = chrono::high_resolution_clock::now();

    TextureManager::BeginTextureLoading();
    auto model = make_unique<AnimationModelResource>();
    if (!model->Load(fileName, GraphicsDevice::GetDevice(), isConvert))
    {
        TextureManager::EndTextureLoading();
        auto end = chrono::high_resolution_clock::now();
        result.ElapsedMs = chrono::duration<double, milli>(end - start).count();
        result.Error = "Animation model load failed";
        Debug::Log("Anim model load failed: %s (%.2f ms)\n", fileName, result.ElapsedMs);
        return result;
    }

    result.ModelId = (int)m_AnimModels.size();
    m_AnimModels.push_back(move(model));
    TextureManager::EndTextureLoading();

    auto end = chrono::high_resolution_clock::now();
    result.ElapsedMs = chrono::duration<double, milli>(end - start).count();
    result.Succeeded = true;
    return result;
}

ModelManager::LoadModelResult ModelManager::LoadStaticModelDetailed(const char* fileName, bool isConvert)
{
    LoadModelResult result{};
    auto start = chrono::high_resolution_clock::now();

    TextureManager::BeginTextureLoading();
    auto model = make_unique<StaticModelResource>();
    const string ext = GetLowerExtension(fileName);
    bool loaded = false;
    auto derived = make_unique<StaticModelResource>();
    if (derived->LoadDerivedVirtualGeometry(fileName, GraphicsDevice::GetDevice(), isConvert))
    {
        model = std::move(derived);
        loaded = true;
    }
    else
    {
        if (ext != ".vgmesh" && ext != ".vgp2")
        {
            model->CaptureSourceIdentity(std::filesystem::u8path(fileName));
        }
    }
    if (!loaded)
    {
        if (ext == ".obj")
        {
            loaded = model->LoadObj(fileName, GraphicsDevice::GetDevice());
        }
        else if (ext == ".vgmesh" || ext == ".vgp2")
        {
            loaded = model->LoadVirtualGeometry(fileName, GraphicsDevice::GetDevice());
        }
        else if (ext == ".fbx" || ext == ".vrm" || ext == ".pmx" || ext == ".gltf" || ext == ".glb")
        {
            loaded = model->LoadAssimpModel(fileName, GraphicsDevice::GetDevice(), isConvert);
        }
        else
        {
            Debug::Log("ERROR: Unsupported static model extension: %s\n", fileName);
        }
    }

    if (!loaded)
    {
        TextureManager::EndTextureLoading();
        auto end = chrono::high_resolution_clock::now();
        result.ElapsedMs = chrono::duration<double, milli>(end - start).count();
        result.Error = "Static model load failed";
        Debug::Log("Static model load failed: %s (%.2f ms)\n", fileName, result.ElapsedMs);
        return result;
    }

    model->RefreshResourceMap(fileName, isConvert);
    result.ModelId = (int)m_StaticModels.size();
    model->LoadLODMetadata(fileName);
    std::string registryError;
    MaterialManager::Registry().Register(std::filesystem::u8path(fileName), AssetType::Mesh, registryError);
    m_StaticModels.push_back(move(model));
    sourceWatches[result.ModelId] = Watch(fileName, isConvert);
    TextureManager::EndTextureLoading();

    auto end = chrono::high_resolution_clock::now();
    result.ElapsedMs = chrono::duration<double, milli>(end - start).count();
    result.Succeeded = true;
    return result;
}

bool ModelManager::LoadAnimation(int modelId, const char* fileName, const char* name)
{
    if (auto* model = GetAnimModel(modelId))
    {
        return model->LoadAnimation(fileName, name);
    }
    return false;
}

AnimationModelResource* ModelManager::GetAnimModel(int modelId)
{
    const auto owned = m_OwnedAnimModels.find(modelId);
    if (owned != m_OwnedAnimModels.end())
    {
        return owned->second.lock().get();
    }
    if (modelId >= 0 && modelId < (int)m_AnimModels.size())
    {
        return m_AnimModels[modelId].get();
    }
    return nullptr;
}

StaticModelResource* ModelManager::GetStaticModel(int modelId)
{
    if (modelId >= 0 && modelId < (int)m_StaticModels.size())
    {
        return m_StaticModels[modelId].get();
    }
    return nullptr;
}

void ModelManager::Uninit()
{
    // Release the async future before clearing the watch registry.
    sourceScan = {};
    pendingSourceChanges.clear();
    nextSourceScan = {};
    animationLifetime.Shutdown();
    m_OwnedAnimModels.clear();
    for (auto& model : m_AnimModels)
    {
        if (model)
        {
            model->Uninit();
        }
    }
    m_AnimModels.clear();
    m_AnimModelCache.clear();

    for (auto& model : m_StaticModels)
    {
        model->Uninit();
    }
    m_StaticModels.clear();
    m_StaticModelCache.clear();
    sourceWatches.clear();
    retiredModels.clear();
}

bool ModelManager::SaveVirtualGeometrySettings(const std::filesystem::path& path, const VGImportSettings& settings,
                                               std::string& error)
{
    if (!VirtualGeometryImport::Save(path, settings, error))
    {
        return false;
    }
    for (auto& model : m_StaticModels)
    {
        std::error_code ec;
        if (std::filesystem::equivalent(path, std::filesystem::u8path(model->GetSourcePath()), ec) && !ec)
        {
            model->RebuildVirtualGeometry(settings);
        }
    }
    for (auto entity : World::GetView<StaticModelComponent>())
    {
        GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Mesh);
    }
    return true;
}

bool ModelManager::ApplySourceChange(int modelId, bool geometryChanged, bool convert)
{
    auto& model = *m_StaticModels.at(modelId);
    const auto path = model.GetSourcePath();
    if (!geometryChanged && !model.UsesDerivedVirtualGeometry())
    {
        model.LoadLODMetadata(path.c_str());
        model.RebuildVirtualGeometry(model.GetVirtualGeometrySettings());
    }
    else
    {
        // Reload from the source geometry, bypassing a potentially stale derived cache.
        auto& mode = GetGeometryRenderingMode();
        const auto replacement = [&] {
            struct RestoreMode
            {
                GeometryRenderingMode& Mode;
                GeometryRenderingMode Previous;

                ~RestoreMode()
                {
                    Mode = Previous;
                }
            } restore{mode, mode};
            mode = GeometryRenderingMode::Legacy;
            return LoadStaticModelDetailed(path.c_str(), convert);
        }();
        if (!replacement.Succeeded)
        {
            return false; // Keep the last complete mesh while a source file is being written.
        }
        retiredModels.push_back({GraphicsDevice::GetPendingSubmissionFence(), std::move(m_StaticModels[modelId])});
        m_StaticModels[modelId] = std::move(m_StaticModels.back());
        m_StaticModels.pop_back();
        sourceWatches.erase(replacement.ModelId);
    }
    for (auto entity : World::GetView<StaticModelComponent>())
    {
        if (ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId == modelId)
        {
            GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::All);
        }
    }
    return true;
}

void ModelManager::UpdateVirtualGeometry()
{
    const auto completed = GraphicsDevice::GetCompletedFence();
    std::erase_if(retiredModels, [completed](const auto& item) {
        return item.Fence <= completed;
    });
    {
        RenderProfiler::ScopedEvent profile("Model Source Monitoring", nullptr);
        if (sourceScan.valid() && sourceScan.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            pendingSourceChanges = sourceScan.get();
        }
        const auto now = std::chrono::steady_clock::now();
        if (!sourceScan.valid() && pendingSourceChanges.empty() && !sourceWatches.empty() && now >= nextSourceScan)
        {
            nextSourceScan = now + std::chrono::seconds(1);
            const bool requiresOriginal = GetGeometryRenderingMode() == GeometryRenderingMode::Legacy ||
                                          !MeshShaderRenderer::Supported() ||
                                          RenderConfiguration::GetRenderMode() != RenderMode::DEFERRED ||
                                          RendererSettings::GetComputeGBufferEnabled();
            std::unordered_set<int> incompatibleModels;
            if (!requiresOriginal)
            {
                for (auto entity : World::GetView<StaticModelComponent>())
                {
                    const int id = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId;
                    const auto* model = GetStaticModel(id);
                    if (model && model->UsesDerivedVirtualGeometry() && !incompatibleModels.contains(id) &&
                        !GPUDrivenRenderer::SupportsEntity(entity))
                    {
                        incompatibleModels.insert(id);
                    }
                }
            }
            std::vector<SourceScanEntry> entries;
            entries.reserve(sourceWatches.size());
            for (const auto& [id, previous] : sourceWatches)
            {
                const auto& model = *m_StaticModels.at(id);
                entries.push_back({id, model.GetSourcePath(), previous, model.GetSourceDependencyStamps(),
                                   model.UsesDerivedVirtualGeometry() &&
                                       (requiresOriginal || incompatibleModels.contains(id))});
            }
            // Only immutable paths and timestamps cross the thread boundary.
            sourceScan = std::async(std::launch::async, [entries = std::move(entries)] {
                return ScanSources(entries);
            });
        }

        // Importing and publishing meshes uses graphics resources and the main-thread ECS.
        if (!pendingSourceChanges.empty())
        {
            const auto change = pendingSourceChanges.back();
            pendingSourceChanges.pop_back();
            const int id = change.ModelId;
            const auto watched = sourceWatches.find(id);
            if (watched != sourceWatches.end() && watched->second == change.Previous &&
                ApplySourceChange(id, change.Current.Source != change.Previous.Source || change.DependenciesChanged,
                                  change.Current.Convert))
            {
                sourceWatches.at(id) = change.Current;
            }
        }
    }
    std::unordered_set<int> changed;
    for (size_t index = 0; index < m_StaticModels.size(); ++index)
    {
        if (m_StaticModels[index]->PollVirtualGeometry())
        {
            changed.insert(static_cast<int>(index));
        }
        if (const auto watch = sourceWatches.find(static_cast<int>(index)); watch != sourceWatches.end())
        {
            m_StaticModels[index]->PublishDerivedVirtualGeometry(watch->second.Convert);
        }
    }
    if (!changed.empty())
    {
        for (auto entity : World::GetView<StaticModelComponent>())
        {
            const auto& component = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
            if (changed.contains(component.ModelId))
            {
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Mesh);
            }
        }
    }
    for (auto entity : World::GetView<MeshComponent>())
    {
        auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity).NaniteMesh;
        if (mesh && MeshletManager::PollImportedMesh(*mesh))
        {
            GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Mesh);
        }
    }
}

StaticModelResource* ModelManager::FindLoadedStaticModel(const std::filesystem::path& path)
{
    for (const auto& model : m_StaticModels)
    {
        std::error_code ec;
        if (std::filesystem::equivalent(path, std::filesystem::u8path(model->GetSourcePath()), ec) && !ec)
        {
            return model.get();
        }
    }
    return nullptr;
}

const ModelResourceMap* ModelManager::GetResourceMap(int modelId, bool animated)
{
    if (animated)
    {
        const auto* model = GetAnimModel(modelId);
        return model ? &model->GetResourceMap() : nullptr;
    }
    const auto* model = GetStaticModel(modelId);
    return model ? &model->GetResourceMap() : nullptr;
}
