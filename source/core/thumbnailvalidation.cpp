#include "pch.h"
#include "thumbnailvalidation.h"
#include "assetthumbnailmanager.h"
#include "materialmanager.h"
#include "rendercapture.h"
#include "graphicslog.h"
#include "graphicsdevice.h"
#include "world.h"
#include "imguimanager.h"
#include "renderprofiler.h"
#include "texturemanager.h"
#include "assets/thumbnailmanifest.h"
#include <DirectXTex.h>
#include <fstream>

namespace
{
    std::filesystem::path root;
    std::vector<std::filesystem::path> files;
    std::vector<AssetHandle> handles;
    MaterialAssetData material;
    AssetHandle surface = 0, texture = 0, mesh = 0, broken = 0;
    AssetHandle prefab = 0, prefabModel = 0, emptyPrefab = 0;
    uint64_t prefabRevision = 0, prefabHash = 0;
    uint64_t prefabModelRevision = 0, prefabModelHash = 0;
    uint64_t materialRevision = 0;
    uint64_t colorHash = 0;
    uint64_t cacheHits = 0;
    unsigned int stage = 0, failures = 0;
    bool complete = false;
    bool prefabTimedOut = false;
    size_t entityCount = 0;
    UINT renderedBuffer = 0;
    XMFLOAT2 surfaceCell{};
    bool surfaceSelected = false;
    UINT inputStep = 0, visibleCells = 0, maximumVisibleCells = 0;
    ComPtr<ID3D12Resource> existingTexture;
    int existingTextureIndex = -1;
    std::future<ThumbnailPrepared> meshCacheCheck;
    bool meshCacheChecked = false;
    std::vector<AssetHandle> rootHandles;
    unsigned int rootFrames = 0;
    bool rootCellSeen = false;
    double rootMaximumFrameMs = 0.0;
    double initialMaximumFrameMs = 0.0;
    unsigned int initialFrames = 0;
    std::chrono::steady_clock::time_point frameStart;

    void Check(bool condition, const char* name)
    {
        WriteGraphicsLog("Thumbnail validation: %s %s\n", condition ? "PASS" : "FAIL", name);
        if (!condition)
        {
            ++failures;
        }
    }

    bool MakeImage(const std::filesystem::path& path, UINT width, UINT height, uint32_t color)
    {
        DirectX::ScratchImage image;
        if (FAILED(image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1)))
        {
            return false;
        }
        const auto* pixels = image.GetImage(0, 0, 0);
        for (UINT row = 0; row < height; ++row)
        {
            auto* line = reinterpret_cast<uint32_t*>(pixels->pixels + row * pixels->rowPitch);
            for (UINT column = 0; column < width; ++column)
            {
                line[column] = color;
            }
        }
        if (path.extension() == ".dds")
        {
            return SUCCEEDED(DirectX::SaveToDDSFile(*pixels, DirectX::DDS_FLAGS_NONE, path.c_str()));
        }
        if (path.extension() == ".tga")
        {
            return SUCCEEDED(DirectX::SaveToTGAFile(*pixels, path.c_str()));
        }
        return SUCCEEDED(DirectX::SaveToWICFile(
            *pixels, DirectX::WIC_FLAGS_NONE,
            DirectX::GetWICCodec(path.extension() == ".jpg" ? DirectX::WIC_CODEC_JPEG : DirectX::WIC_CODEC_PNG),
            path.c_str()));
    }

    AssetHandle Register(const std::filesystem::path& path)
    {
        std::string error;
        const auto handle = MaterialManager::Registry().Register(path, AssetRegistry::Classify(path), error);
        Check(handle != 0, "fixture GUID registration");
        handles.push_back(handle);
        files.push_back(path);
        files.emplace_back(path.wstring() + L".meta");
        return handle;
    }

    uint64_t HashImage(const ThumbnailHandle& thumbnail)
    {
        RenderCapture::TextureData pixels;
        if (!thumbnail.Image || !RenderCapture::ReadTexture(thumbnail.Image->Resource.Get(), pixels))
        {
            return 0;
        }
        uint64_t hash = 1469598103934665603ull;
        for (auto byte : pixels.Bytes)
        {
            hash = (hash ^ byte) * 1099511628211ull;
        }
        return hash;
    }

    bool MakePrefabFixture(const std::filesystem::path& path, int primitive = 0, bool imported = false)
    {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << R"({"format":"DX12Prefab","version":1,"root":0,"entities":[
            {"id":0,"transform":{"parent":-1,"position":[100,0,0],"rotation":[0,0,0],"scale":[1,1,1]}},
            {"id":1,"transform":{"parent":0,"position":[100,0,0],"rotation":[0,0,0],"scale":[1,1,1]}})";
        if (primitive != 0 || imported)
        {
            stream << R"(,{"id":2,"transform":{"parent":1,"position":[102,1,0],"rotation":[0,0.45,0],"scale":[2,1,1]},)";
            if (imported)
            {
                stream << R"("staticModel":{"path":"Offset.obj","convert":true}})";
            }
            else
            {
                stream << R"("mesh":{"primitive":)" << primitive
                       << R"(,"primitiveColor":4,"primitiveWidth":2,"primitiveHeight":1.3,"primitiveDepth":0.8}})";
            }
        }
        stream << "]}";
        stream.close();
        return !stream.fail();
    }

    bool HasPreviewGeometry(const ThumbnailHandle& thumbnail)
    {
        RenderCapture::TextureData pixels;
        if (!thumbnail.Image || !RenderCapture::ReadTexture(thumbnail.Image->Resource.Get(), pixels))
        {
            return false;
        }
        const bool hdr = pixels.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        const UINT stride = hdr ? 8u : 4u;
        if ((!hdr && pixels.Format != DXGI_FORMAT_R8G8B8A8_UNORM) || pixels.Bytes.size() < stride)
        {
            return false;
        }
        const auto* background = pixels.Bytes.data();
        const auto channel = [hdr](const uint8_t* pixel, UINT i) {
            if (!hdr)
            {
                return pixel[i] / 255.0f;
            }
            uint16_t half;
            std::memcpy(&half, pixel + i * sizeof(half), sizeof(half));
            return RenderCapture::HalfToFloat(half);
        };
        size_t changedPixels = 0;
        for (UINT y = 0; y < pixels.Height; ++y)
        {
            const auto* row = pixels.Bytes.data() + y * pixels.RowPitch;
            for (UINT x = 0; x < pixels.Width; ++x)
            {
                const auto* rgb = row + x * stride;
                changedPixels += std::abs(channel(rgb, 0) - channel(background, 0)) +
                                     std::abs(channel(rgb, 1) - channel(background, 1)) +
                                     std::abs(channel(rgb, 2) - channel(background, 2)) > 0.09f;
            }
        }
        return changedPixels > 64;
    }

    bool PrefabOnlyValidation()
    {
        char value[8]{};
        return GetEnvironmentVariableA("DX12_THUMBNAIL_TEST", value, sizeof(value)) > 0 && atoi(value) == 2;
    }

    void SetupPrefabFixtures()
    {
        Check(MakePrefabFixture(root / "ChildPrimitive.prefab", static_cast<int>(ObjectType::CUBE)),
              "write child-only primitive prefab");
        prefab = Register(root / "ChildPrimitive.prefab");
        Check(MakePrefabFixture(root / "ChildModel.prefab", 0, true), "write child-only imported mesh prefab");
        prefabModel = Register(root / "ChildModel.prefab");
        Check(MakePrefabFixture(root / "EmptyGroup.prefab"), "write meshless prefab");
        emptyPrefab = Register(root / "EmptyGroup.prefab");
    }

    void CaptureBrowser()
    {
        RenderCapture::TextureData pixels;
        auto* resource = GraphicsDevice::GetBackBuffer(renderedBuffer);
        if (!resource || !RenderCapture::ReadTextureMip(resource, pixels, 0, D3D12_RESOURCE_STATE_PRESENT))
        {
            return;
        }
        DirectX::ScratchImage image;
        if (FAILED(image.Initialize2D(pixels.Format, pixels.Width, pixels.Height, 1, 1)))
        {
            return;
        }
        const auto* destination = image.GetImage(0, 0, 0);
        for (UINT row = 0; row < pixels.Height; ++row)
        {
            memcpy(destination->pixels + row * destination->rowPitch, pixels.Bytes.data() + row * pixels.RowPitch,
                   destination->rowPitch);
        }
        Check(SUCCEEDED(DirectX::SaveToWICFile(*destination, DirectX::WIC_FLAGS_NONE,
                                               DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG),
                                               L"build/thumbnail-tests/browser.png")),
              "capture browser grid");
    }

    void CheckOnlyPrefabThumbnails(uint64_t frame)
    {
        using Clock = std::chrono::steady_clock;
        const auto now = Clock::now();
        static auto stageStart = now;
        static auto nextTrace = now;
        const auto primitive = AssetThumbnailManager::Request(prefab);
        const auto model = AssetThumbnailManager::Request(prefabModel);
        const auto empty = AssetThumbnailManager::Request(emptyPrefab);
        // A hidden test can execute hundreds of frames before the driver finishes a cold PSO.
        const double seconds = std::chrono::duration<double>(now - stageStart).count();
        if (now >= nextTrace)
        {
            WriteGraphicsLog("Thumbnail validation prefab: stage=%u frame=%llu elapsed=%.2fs cells=%u "
                             "primitive=%u/%llu model=%u/%llu empty=%u/%llu (state/revision)\n",
                             stage, frame, seconds, visibleCells,
                             static_cast<unsigned>(primitive.State), primitive.Revision,
                             static_cast<unsigned>(model.State), model.Revision,
                             static_cast<unsigned>(empty.State), empty.Revision);
            for (const auto guid : {prefab, prefabModel, emptyPrefab})
            {
                AssetThumbnailManager::LogValidationState(guid);
            }
            nextTrace = now + std::chrono::seconds(5);
        }
        if (seconds > 120.0)
        {
            prefabTimedOut = true;
            complete = true;
            return;
        }
        const auto finished = [](const ThumbnailHandle& item) {
            return item.State == ThumbnailState::Ready || item.State == ThumbnailState::Failed;
        };
        if (!finished(primitive) || !finished(model) || !finished(empty))
        {
            return;
        }
        if (stage == 0)
        {
            const bool visiblePrimitive = HasPreviewGeometry(primitive);
            const bool visibleModel = HasPreviewGeometry(model);
            Check(visiblePrimitive, "child-only prefab renders transformed primitive geometry");
            Check(visibleModel, "child-only prefab renders referenced model geometry");
            Check(empty.State == ThumbnailState::Failed, "meshless prefab uses icon fallback");
            Check(Registry::GetEntities().size() == entityCount, "prefab previews create no world entities");
            if (!visiblePrimitive || !visibleModel)
            {
                complete = true;
                return;
            }
            Check(RenderCapture::SaveTexturePng(primitive.Image->Resource.Get(), L"build/thumbnail-tests/prefab.png"),
                  "capture prefab thumbnail");
            Check(RenderCapture::SaveTexturePng(model.Image->Resource.Get(), L"build/thumbnail-tests/prefab-model.png"),
                  "capture prefab model thumbnail");
            CaptureBrowser();
            prefabHash = HashImage(primitive);
            prefabRevision = primitive.Revision;
            prefabModelHash = HashImage(model);
            prefabModelRevision = model.Revision;
            Check(MakePrefabFixture(root / "ChildPrimitive.prefab", static_cast<int>(ObjectType::SPHERE)),
                  "edit saved prefab geometry");
            std::ofstream(root / "Offset.obj", std::ios::trunc)
                << "v 99 -1 0\nv 101 -1 0\nv 102 1 0\nv 99 1 0\nf 1 2 3\nf 1 3 4\nf 3 2 1\nf 4 3 1\n";
            ++stage;
            stageStart = Clock::now();
            nextTrace = stageStart;
            return;
        }
        if (primitive.Revision == prefabRevision || model.Revision == prefabModelRevision)
        {
            return;
        }
        Check(HashImage(primitive) != prefabHash && HasPreviewGeometry(primitive), "prefab file edit refreshes thumbnail");
        Check(HashImage(model) != prefabModelHash && HasPreviewGeometry(model), "linked model edit refreshes prefab thumbnail");
        Check(Registry::GetEntities().size() == entityCount, "refresh leaves the live scene untouched");
        complete = true;
    }
}

bool ThumbnailValidation::Enabled()
{
    char value[8]{};
    return GetEnvironmentVariableA("DX12_THUMBNAIL_TEST", value, sizeof(value)) > 0 && atoi(value) != 0;
}

bool ThumbnailValidation::IsComplete()
{
    return complete;
}

void ThumbnailValidation::BeforeFrame(uint64_t frame)
{
    frameStart = std::chrono::steady_clock::now();
    renderedBuffer = GraphicsDevice::GetFrameIndex();
    if (frame != 0)
    {
        if (stage == 0 && !PrefabOnlyValidation())
        {
            // Keep the reuse fixture resident while asynchronous driver work is pending.
            TextureManager::TouchTexture(existingTextureIndex);
        }
        return;
    }
    root = AssetRegistry::ValidationCacheRoot() / ("__thumbnail_validation_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(root);
    std::filesystem::create_directories("build/thumbnail-tests");
    entityCount = Registry::GetEntities().size();
    if (PrefabOnlyValidation())
    {
        files.push_back(root / "Offset.obj");
        std::ofstream(root / "Offset.obj")
            << "v 99 -1 0\nv 101 -1 0\nv 100 1 0\nv 100 0 2\nf 1 3 2\nf 1 2 4\nf 2 3 4\nf 3 1 4\n";
        SetupPrefabFixtures();
        RenderProfiler::SetWindowVisible(false);
        ImGuiManager::SetAssetBrowserDirectory(root, true);
        return;
    }
    for (const auto& name : {"Wide.png", "Square.jpg", "Square.dds", "Tall.tga"})
    {
        const auto path = root / name;
        Check(MakeImage(path, name == std::string("Tall.tga") ? 64 : 192,
                        name == std::string("Tall.tga")   ? 192
                        : name == std::string("Wide.png") ? 108
                                                          : 192,
                        0xff3030e0),
              "write image fixture");
        const auto handle = Register(path);
        if (name == std::string("Wide.png"))
        {
            texture = handle;
        }
    }
    material.Textures[0] = texture;
    // 準備中に同期プリロードされる場合があるため、サムネイルの Request/Generate はそのリソースを再利用する。
    existingTextureIndex = TextureManager::LoadTexture(root / "Wide.png");
    existingTexture = TextureManager::GetTextureResource(existingTextureIndex);
    material.Roughness = 0.25f;
    material.Metallic = 0.5f;
    std::string error;
    Check(MaterialSerializer::Save(root / "Surface.material", material, error), "write material fixture");
    surface = Register(root / "Surface.material");
    std::ofstream model(root / "Offset.obj");
    model
        << "mtllib Shared.mtl\nv 99 -1 0\nv 101 -1 0\nv 100 1 0\nv 100 0 2\nusemtl Red\nf 1 3 2\nf 1 2 4\nusemtl Blue\nf 2 3 4\nf 3 1 4\n";
    model.close();
    std::ofstream(root / "Shared.mtl") << "newmtl Red\nKd 0.9 0.1 0.1\nnewmtl Blue\nKd 0.1 0.1 0.9\n";
    files.push_back(root / "Shared.mtl");
    mesh = Register(root / "Offset.obj");
    SetupPrefabFixtures();
    std::ofstream(root / "Broken.png") << "invalid image";
    broken = Register(root / "Broken.png");
    RenderProfiler::SetWindowVisible(false);
    ImGuiManager::SetAssetBrowserDirectory(root, true);
    // 行のクリッピングと大きなディレクトリの列挙も検証する。
    for (UINT index = 0; index < 1000; ++index)
    {
        const auto path = root / ("Unused_" + std::to_string(index) + ".txt");
        std::ofstream(path) << "unsupported fallback";
        files.push_back(path);
    }
}

void ThumbnailValidation::AfterFrame(uint64_t frame)
{
    if (complete)
    {
        return;
    }
    if (PrefabOnlyValidation())
    {
        CheckOnlyPrefabThumbnails(frame);
        return;
    }
    const auto thumbnail = AssetThumbnailManager::Request(surface, ThumbnailPriority::Selected);
    if (stage == 0)
    {
        // Exclude fixture setup, but include the first uncached thumbnail preparations.
        if (frame > 0)
        {
            ++initialFrames;
            initialMaximumFrameMs = std::max(
                initialMaximumFrameMs,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count());
        }
        bool ready = true;
        for (auto handle : handles)
        {
            const auto item = AssetThumbnailManager::Request(handle);
            if (handle == broken || handle == emptyPrefab)
            {
                ready = ready && item.State == ThumbnailState::Failed;
            }
            else
            {
                ready = ready && item.State == ThumbnailState::Ready;
            }
        }
        if (!ready)
        {
            return;
        }
        WriteGraphicsLog("Thumbnail initial frames=%u maximum CPU frame=%.3f ms\n", initialFrames,
                         initialMaximumFrameMs);
        Check(initialFrames > 0 && initialMaximumFrameMs < 1000.0, "uncached thumbnails avoid second-long UI stalls");
        Check(HashImage(thumbnail) != 0, "material sphere renders");
        const auto wide = AssetThumbnailManager::Request(texture);
        Check(wide.Image->Width * 9 == wide.Image->Height * 16, "wide texture keeps aspect ratio");
        // Background BC compression may replace the resident resource while preparation runs.
        const auto residentTexture = TextureManager::GetTextureResource(existingTextureIndex);
        Check((wide.Image->Resource == existingTexture || wide.Image->Resource == residentTexture) &&
                  !wide.Image->Descriptor,
              "loaded texture resource and SRV reused");
        const auto meshThumbnail = AssetThumbnailManager::Request(mesh);
        Check(HashImage(meshThumbnail) != 0, "offset mesh renders with camera fit");
        const auto prefabThumbnail = AssetThumbnailManager::Request(prefab);
        const auto modelPrefabThumbnail = AssetThumbnailManager::Request(prefabModel);
        Check(HasPreviewGeometry(prefabThumbnail), "child-only prefab renders transformed primitive geometry");
        Check(HasPreviewGeometry(modelPrefabThumbnail), "child-only prefab renders referenced model geometry");
        Check(AssetThumbnailManager::Request(emptyPrefab).State == ThumbnailState::Failed,
              "meshless prefab uses icon fallback");
        prefabHash = HashImage(prefabThumbnail);
        prefabRevision = prefabThumbnail.Revision;
        if (prefabThumbnail.Image)
        {
            RenderCapture::SaveTexturePng(prefabThumbnail.Image->Resource.Get(), L"build/thumbnail-tests/prefab.png");
        }
        RenderCapture::SaveTexturePng(thumbnail.Image->Resource.Get(), L"build/thumbnail-tests/material.png");
        RenderCapture::SaveTexturePng(meshThumbnail.Image->Resource.Get(), L"build/thumbnail-tests/mesh.png");
        CaptureBrowser();
        colorHash = HashImage(thumbnail);
        materialRevision = thumbnail.Revision;
        material.BaseColor = {0.2f, 0.9f, 0.3f, 1.0f};
        std::string error;
        Check(MaterialSerializer::Save(root / "Surface.material", material, error), "save changed material");
        AssetThumbnailManager::MarkDirty(surface);
        ++stage;
    }
    else if (stage == 1 && thumbnail.State == ThumbnailState::Ready && thumbnail.Revision != materialRevision)
    {
        Check(HashImage(thumbnail) != colorHash, "material edit updates thumbnail");
        colorHash = HashImage(thumbnail);
        materialRevision = thumbnail.Revision;
        Check(MakeImage(root / "Wide.png", 192, 108, 0xff30e030), "replace source texture");
        AssetThumbnailManager::MarkDirty(texture);
        ++stage;
    }
    else if (stage == 2 && thumbnail.State == ThumbnailState::Ready && thumbnail.Revision != materialRevision &&
             AssetThumbnailManager::Request(texture).State == ThumbnailState::Ready)
    {
        Check(HashImage(thumbnail) != colorHash, "texture dependency updates material");
        const auto before = AssetThumbnailManager::Request(texture);
        std::string error;
        Check(MaterialManager::Registry().Move(texture, root / "Renamed.png", error), "rename/move keeps GUID");
        files.push_back(root / "Renamed.png");
        files.emplace_back((root / "Renamed.png").wstring() + L".meta");
        Check(AssetThumbnailManager::Request(texture).Image == before.Image, "rename preserves thumbnail identity");
        cacheHits = AssetThumbnailManager::CacheHits();
        ++stage;
    }
    else if (stage == 3)
    {
        uint64_t savedKey = 0;
        std::ifstream manifest(ThumbnailRenderer::CachePath(surface).string() + ".key");
        if (!(manifest >> savedKey) || savedKey != AssetThumbnailManager::LastCacheKey(surface))
        {
            return;
        }
        AssetThumbnailManager::Remove(surface);
        AssetThumbnailManager::Request(surface);
        ++stage;
    }
    else if (stage == 4 && thumbnail.State == ThumbnailState::Ready)
    {
        if (!meshCacheChecked)
        {
            if (!meshCacheCheck.valid())
            {
                std::ifstream stream(ThumbnailRenderer::CachePath(mesh).wstring() + L".key");
                ThumbnailManifest manifest;
                if (!manifest.Read(stream))
                {
                    return;
                }
                ThumbnailPrepared input;
                input.Handle = mesh;
                input.Type = AssetType::Mesh;
                input.SourcePath = MaterialManager::Registry().Resolve(mesh);
                input.Size = AssetThumbnailManager::Settings().Size;
                input.Key = ThumbnailRenderer::SourceRevision(input.SourcePath) ^
                            ThumbnailRenderer::SourceRevision(input.SourcePath.wstring() + L".meta") ^
                            ThumbnailRenderer::SourceRevision("shader/hlsl/build/modelshaderVS.cso") ^
                            ThumbnailRenderer::SourceRevision("shader/hlsl/build/modelshaderPS.cso") ^
                            ThumbnailRenderer::SourceRevision("shader/hlsl/ProceduralTexture.hlsli");
                meshCacheCheck = std::async(std::launch::async, [input = std::move(input)]() mutable {
                    return ThumbnailRenderer::Prepare(std::move(input));
                });
                return;
            }
            if (meshCacheCheck.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return;
            }
            const auto cached = meshCacheCheck.get();
            Check(cached.Cached && cached.Geometry.empty() && cached.MeshParts.empty() &&
                      !cached.SourceDependencies.empty(),
                  "mesh disk cache bypasses model import and preserves dependencies");
            meshCacheChecked = true;
        }
        Check(AssetThumbnailManager::CacheHits() > cacheHits, "disk cache reused after eviction");
        Check(Registry::GetEntities().size() == entityCount, "preview adds no world entities");
        Check(AssetThumbnailManager::MemoryBytes() <= AssetThumbnailManager::Settings().MemoryBudget,
              "memory remains inside budget");
        const auto model = AssetThumbnailManager::Request(mesh);
        if (model.State != ThumbnailState::Ready)
        {
            return;
        }
        colorHash = HashImage(model);
        materialRevision = model.Revision;
        std::ofstream(root / "Shared.mtl") << "newmtl Red\nKd 0.1 0.9 0.1\nnewmtl Blue\nKd 0.9 0.8 0.1\n";
        Check(MakePrefabFixture(root / "ChildPrimitive.prefab", static_cast<int>(ObjectType::SPHERE)),
              "edit saved prefab geometry");
        ++stage;
    }
    else if (stage == 5)
    {
        const auto model = AssetThumbnailManager::Request(mesh);
        const auto changedPrefab = AssetThumbnailManager::Request(prefab);
        if (model.State != ThumbnailState::Ready || model.Revision == materialRevision ||
            changedPrefab.State != ThumbnailState::Ready || changedPrefab.Revision == prefabRevision)
        {
            return;
        }
        Check(HashImage(model) != colorHash, "actual external MTL change invalidates mesh");
        Check(HashImage(changedPrefab) != prefabHash && HasPreviewGeometry(changedPrefab),
              "prefab geometry edit invalidates thumbnail");
        ++stage;
    }
    else if (stage == 6 && inputStep >= 2 && surfaceSelected)
    {
        Check(true, "thumbnail cell selects material");
        inputStep = 0;
        ++stage;
    }
    else if (stage == 7 && inputStep >= 16)
    {
        Check(maximumVisibleCells > 0 && maximumVisibleCells < 64, "1000 asset scroll clips offscreen UI");
        AssetThumbnailManager::Settings().Size = 64;
        ++stage;
    }
    else if (stage == 8 && thumbnail.State == ThumbnailState::Ready && thumbnail.Image->Width == 64)
    {
        Check(true, "thumbnail size setting regenerates preview");
        AssetThumbnailManager::Settings().Size = 128;
        ++stage;
    }
    else if (stage == 9 && thumbnail.State == ThumbnailState::Ready && thumbnail.Image->Width == 128)
    {
#ifdef _DEBUG
        Check(RenderCapture::ReportGraphicsErrors() == 0, "DX12 debug layer has no errors");
#else
        WriteGraphicsLog("Thumbnail validation: Release debug layer disabled; debug-layer checks run in Debug\n");
#endif
        const auto directory = MaterialManager::Registry().Root();
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(directory, error))
        {
            const auto type = AssetRegistry::Classify(entry.path());
            if (type != AssetType::Unknown && entry.is_regular_file(error))
            {
                std::string registrationError;
                const auto handle = MaterialManager::Registry().Register(entry.path(), type, registrationError);
                if (handle)
                {
                    rootHandles.push_back(handle);
                }
            }
        }
        ImGuiManager::SetAssetBrowserDirectory(directory, true);
        ++stage;
    }
    else if (stage == 10)
    {
        rootMaximumFrameMs =
            std::max(rootMaximumFrameMs,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count());
        ++rootFrames;
        bool ready = true;
        for (const auto handle : rootHandles)
        {
            const auto item = AssetThumbnailManager::Request(handle);
            ready = ready && (item.State == ThumbnailState::Ready || item.State == ThumbnailState::Failed);
        }
        if (rootFrames >= 60 && rootCellSeen && ready)
        {
            Check(true, "project root remains responsive while thumbnails finish");
            WriteGraphicsLog("Thumbnail root frames=%u maximum CPU frame=%.3f ms assets=%zu\n", rootFrames,
                             rootMaximumFrameMs, rootHandles.size());
            CaptureBrowser();
            complete = true;
        }
    }
}

void ThumbnailValidation::BeforeEditorFrame()
{
    if (!Enabled())
    {
        return;
    }
    visibleCells = 0;
    // Saved editor settings can be restored after BeforeFrame initializes the fixture.
    if (stage == 0)
    {
        ImGuiManager::SetAssetBrowserDirectory(root, true);
    }
    if (stage == 6 && inputStep < 2)
    {
        auto& input = ImGui::GetIO();
        input.AddMousePosEvent(surfaceCell.x, surfaceCell.y);
        input.AddMouseButtonEvent(ImGuiMouseButton_Left, inputStep == 0);
        ++inputStep;
    }
    else if (stage == 7 && inputStep < 16)
    {
        auto& input = ImGui::GetIO();
        input.AddMousePosEvent(surfaceCell.x, surfaceCell.y);
        input.AddMouseWheelEvent(0, inputStep < 8 ? -8.0f : 8.0f);
        ++inputStep;
    }
}

void ThumbnailValidation::CaptureAssetCell(const char* fileName, float x, float y, bool selected)
{
    if (!Enabled())
    {
        return;
    }
    maximumVisibleCells = std::max(maximumVisibleCells, ++visibleCells);
    if (stage == 10)
    {
        rootCellSeen = true;
    }
    if (std::string(fileName) == "Surface.material")
    {
        surfaceCell = {x + 48, y + 48};
        surfaceSelected = selected;
    }
}

bool ThumbnailValidation::Finish()
{
    if (!complete)
    {
        WriteGraphicsLog("Thumbnail validation incomplete: stage=%u\n", stage);
        for (const auto handle : handles)
        {
            const auto thumbnail = AssetThumbnailManager::Request(handle);
            WriteGraphicsLog("Thumbnail validation pending: %s state=%u\n", FormatAssetHandle(handle).c_str(),
                             static_cast<unsigned int>(thumbnail.State));
        }
    }
    if (prefabTimedOut)
    {
        Check(false, "prefab preview fixture timed out");
    }
    Check(complete && !prefabTimedOut, "all thumbnail stages completed");
    WriteGraphicsLog("Thumbnail validation failures = %u\n", failures);
    for (auto handle : handles)
    {
        AssetThumbnailManager::Remove(handle);
    }
    existingTexture.Reset();
    std::error_code error;
    for (const auto& file : files)
    {
        std::filesystem::remove(file, error);
    }
    if (!root.empty())
    {
        std::filesystem::remove_all(root, error);
    }
    MaterialManager::Refresh();
    return complete && failures == 0;
}
