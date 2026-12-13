#include "pch.h"
#include "../cachepaths.h"
#include "thumbnailrenderer.h"
#include "niagararenderer.h"
#include "thumbnailmeshio.h"
#include "graphicsdevice.h"
#include "frameconstants.h"
#include "texturemanager.h"
#include "ktxbasis.h"
#include "materialmanager.h"
#include "assets/noiseasset.h"
#include "assets/thumbnailcache.h"
#include "assets/texturecachestorage.h"
#include "assets/thumbnailmanifest.h"
#include "editor/prefabformat.h"
#include "virtualgeometry/virtualgeometrypagecache.h"
#include "scene/scenefile.h"
#include "primitivegeometry.h"
#include <cimport.h>
#include <postprocess.h>
#include <scene.h>
#include <fstream>
#include <sstream>
#include <iomanip>

namespace
{
    struct InFlightImage
    {
        uint64_t Fence;
        std::shared_ptr<ThumbnailGpuImage> Image;
    };

    std::vector<InFlightImage> inFlight;

    void Retain(const std::shared_ptr<ThumbnailGpuImage>& image)
    {
        inFlight.push_back({GraphicsDevice::GetPendingSubmissionFence(), image});
    }

    uint64_t Combine(uint64_t hash, uint64_t value)
    {
        return (hash ^ value) * 1099511628211ull;
    }

    bool Decode(ThumbnailSourceImage& source, UINT maximumSize, std::string& error)
    {
        if (source.Borrowed || source.Decoded || (source.Path.empty() && source.Encoded.empty()))
        {
            return true;
        }
        DirectX::ScratchImage image;
        DirectX::TexMetadata metadata;
        auto extension = source.Path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        HRESULT result = E_FAIL;
        if (KtxBasis::IsKtx2(source.Encoded.data(), source.Encoded.size()))
        {
            result = KtxBasis::Load(source.Encoded.data(), source.Encoded.size(), TextureUsage::Color, metadata, image);
        }
        else if (!source.Encoded.empty())
        {
            result = DirectX::LoadFromWICMemory(source.Encoded.data(), source.Encoded.size(), DirectX::WIC_FLAGS_NONE,
                                                &metadata, image);
            if (FAILED(result))
            {
                result = DirectX::LoadFromDDSMemory(source.Encoded.data(), source.Encoded.size(),
                                                    DirectX::DDS_FLAGS_NONE, &metadata, image);
            }
            if (FAILED(result))
            {
                result = DirectX::LoadFromTGAMemory(source.Encoded.data(), source.Encoded.size(), &metadata, image);
            }
        }
        else if (extension == ".dds")
        {
            result = DirectX::LoadFromDDSFile(source.Path.c_str(), DirectX::DDS_FLAGS_NONE, &metadata, image);
        }
        else if (extension == ".ktx2")
        {
            result = KtxBasis::LoadFile(source.Path, TextureUsage::Color, metadata, image);
        }
        else if (extension == ".tga")
        {
            result = DirectX::LoadFromTGAFile(source.Path.c_str(), &metadata, image);
        }
        else if (extension == ".hdr")
        {
            result = DirectX::LoadFromHDRFile(source.Path.c_str(), &metadata, image);
        }
        else
        {
            result = DirectX::LoadFromWICFile(source.Path.c_str(), DirectX::WIC_FLAGS_NONE, &metadata, image);
        }
        if (FAILED(result) || metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || metadata.arraySize != 1 ||
            metadata.IsCubemap())
        {
            error = "Unsupported or unreadable 2D texture: " + source.Path.generic_string();
            return false;
        }
        DirectX::ScratchImage converted;
        if (DirectX::IsCompressed(metadata.format))
        {
            result = DirectX::Decompress(*image.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, converted);
        }
        else if (metadata.format != DXGI_FORMAT_R8G8B8A8_UNORM)
        {
            result = DirectX::Convert(*image.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, DirectX::TEX_FILTER_DEFAULT,
                                      0, converted);
        }
        else
        {
            result = S_OK;
        }
        if (FAILED(result))
        {
            error = "Unsupported texture format";
            return false;
        }
        const auto* pixels = converted.GetImageCount() ? converted.GetImage(0, 0, 0) : image.GetImage(0, 0, 0);
        const float scale = std::min(1.0f, static_cast<float>(maximumSize) /
                                               static_cast<float>(std::max(pixels->width, pixels->height)));
        source.Decoded = std::make_unique<DirectX::ScratchImage>();
        result = DirectX::Resize(*pixels, std::max<size_t>(1, static_cast<size_t>(pixels->width * scale)),
                                 std::max<size_t>(1, static_cast<size_t>(pixels->height * scale)),
                                 DirectX::TEX_FILTER_DEFAULT, *source.Decoded);
        if (FAILED(result))
        {
            error = "Thumbnail resize failed";
            return false;
        }
        return true;
    }

    ThumbnailPrepared::MeshPart ReadMeshMaterial(const aiScene& scene, const aiMesh& mesh,
                                                 const std::filesystem::path& modelPath, bool allowBorrow)
    {
        ThumbnailPrepared::MeshPart part;
        if (mesh.mMaterialIndex >= scene.mNumMaterials)
        {
            return part;
        }
        const auto& source = *scene.mMaterials[mesh.mMaterialIndex];
        aiColor4D color(1, 1, 1, 1);
        if (source.Get(AI_MATKEY_BASE_COLOR, color) != AI_SUCCESS)
        {
            source.Get(AI_MATKEY_COLOR_DIFFUSE, color);
        }
        part.Material.BaseColor = {color.r, color.g, color.b, color.a};
        source.Get(AI_MATKEY_METALLIC_FACTOR, part.Material.Metallic);
        source.Get(AI_MATKEY_ROUGHNESS_FACTOR, part.Material.Roughness);
        float opacity = 1;
        source.Get(AI_MATKEY_OPACITY, opacity);
        part.Material.BaseColor[3] *= opacity;
        if (part.Material.BaseColor[3] < 1)
        {
            part.Material.Surface = MaterialSurface::Transparent;
        }
        int twoSided = 0;
        source.Get(AI_MATKEY_TWOSIDED, twoSided);
        if (twoSided)
        {
            part.Material.Cull = MaterialCull::None;
        }
        const aiTextureType types[] = {aiTextureType_BASE_COLOR,        aiTextureType_NORMALS,  aiTextureType_UNKNOWN,
                                       aiTextureType_AMBIENT_OCCLUSION, aiTextureType_EMISSIVE, aiTextureType_HEIGHT};
        for (size_t slot = 0; slot < part.Textures.size(); ++slot)
        {
            aiString reference;
            auto status = source.GetTexture(types[slot], 0, &reference);
            if (slot == 0 && status != AI_SUCCESS)
            {
                status = source.GetTexture(aiTextureType_DIFFUSE, 0, &reference);
            }
            if (status != AI_SUCCESS)
            {
                continue;
            }
            auto& texture = part.Textures[slot];
            if (const auto* embedded = scene.GetEmbeddedTexture(reference.C_Str()))
            {
                texture.Identity = modelPath.generic_string() + "|" + reference.C_Str();
                if (!embedded->mHeight)
                {
                    const auto* bytes = reinterpret_cast<const uint8_t*>(embedded->pcData);
                    texture.Encoded.assign(bytes, bytes + embedded->mWidth);
                }
                else
                {
                    DirectX::ScratchImage decoded;
                    if (SUCCEEDED(decoded.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, embedded->mWidth, embedded->mHeight,
                                                       1, 1)))
                    {
                        const auto* image = decoded.GetImage(0, 0, 0);
                        for (UINT row = 0; row < embedded->mHeight; ++row)
                        {
                            auto* destination = image->pixels + row * image->rowPitch;
                            for (UINT column = 0; column < embedded->mWidth; ++column)
                            {
                                const auto pixel = embedded->pcData[row * embedded->mWidth + column];
                                destination[column * 4] = pixel.r;
                                destination[column * 4 + 1] = pixel.g;
                                destination[column * 4 + 2] = pixel.b;
                                destination[column * 4 + 3] = pixel.a;
                            }
                        }
                        texture.Decoded = std::make_unique<DirectX::ScratchImage>();
                        const float scale = std::min(1.0f, 256.0f / std::max(embedded->mWidth, embedded->mHeight));
                        if (FAILED(DirectX::Resize(*image,
                                                   std::max<size_t>(1, static_cast<size_t>(embedded->mWidth * scale)),
                                                   std::max<size_t>(1, static_cast<size_t>(embedded->mHeight * scale)),
                                                   DirectX::TEX_FILTER_DEFAULT, *texture.Decoded)))
                        {
                            texture.Decoded.reset();
                        }
                    }
                }
            }
            else
            {
                texture.Path =
                    (modelPath.parent_path() / std::filesystem::u8path(reference.C_Str())).lexically_normal();
                texture.BorrowedDescriptor = allowBorrow ? TextureManager::FindLoadedTexture(texture.Path) : -1;
                if (texture.BorrowedDescriptor >= 0)
                {
                    texture.Borrowed = TextureManager::GetTextureResource(texture.BorrowedDescriptor);
                }
            }
        }
        return part;
    }

    bool ReadMeshNode(const aiScene& scene, const aiNode& node, const aiMatrix4x4& parent, ThumbnailPrepared& input,
                      size_t limit)
    {
        auto& vertices = input.Geometry;
        const auto transform = parent * node.mTransformation;
        auto normalTransform = aiMatrix3x3(transform);
        normalTransform.Inverse().Transpose();
        for (unsigned int index = 0; index < node.mNumMeshes; ++index)
        {
            const auto& mesh = *scene.mMeshes[node.mMeshes[index]];
            auto part = ReadMeshMaterial(scene, mesh, input.SourcePath, input.AllowBorrow);
            part.FirstVertex = static_cast<UINT>(vertices.size());
            aiColor4D color(1, 1, 1, 1);
            if (mesh.mMaterialIndex < scene.mNumMaterials)
            {
                scene.mMaterials[mesh.mMaterialIndex]->Get(AI_MATKEY_COLOR_DIFFUSE, color);
            }
            for (unsigned int faceIndex = 0; faceIndex < mesh.mNumFaces; ++faceIndex)
            {
                const auto& face = mesh.mFaces[faceIndex];
                if (face.mNumIndices != 3)
                {
                    continue;
                }
                if (vertices.size() > limit || limit - vertices.size() < 3)
                {
                    input.Error = "Thumbnail mesh exceeds its vertex budget";
                    return false;
                }
                for (unsigned int corner = 0; corner < 3; ++corner)
                {
                    const auto vertexIndex = face.mIndices[corner];
                    const auto position = transform * mesh.mVertices[vertexIndex];
                    auto normal =
                        mesh.HasNormals() ? normalTransform * mesh.mNormals[vertexIndex] : aiVector3D(0, 1, 0);
                    normal.Normalize();
                    const auto uv = mesh.HasTextureCoords(0) ? mesh.mTextureCoords[0][vertexIndex] : aiVector3D();
                    vertices.push_back({{position.x, position.y, position.z},
                                        {normal.x, normal.y, normal.z},
                                        {uv.x, uv.y},
                                        {1, 1, 1, 10}});
                }
            }
            part.VertexCount = static_cast<UINT>(vertices.size()) - part.FirstVertex;
            if (part.VertexCount)
            {
                input.MeshParts.push_back(std::move(part));
            }
        }
        for (unsigned int child = 0; child < node.mNumChildren; ++child)
        {
            if (!ReadMeshNode(scene, *node.mChildren[child], transform, input, limit))
            {
                return false;
            }
        }
        return true;
    }

    uint64_t MeshDependencyRevision(const std::filesystem::path& path)
    {
        return ThumbnailRenderer::SourceRevision(path) ^
               ThumbnailRenderer::SourceRevision(path.wstring() + L".meta");
    }

    void ImportThumbnailMesh(ThumbnailPrepared& input, size_t limit)
    {
        std::vector<std::filesystem::path> importedFiles;
        ThumbnailMeshIO io(importedFiles);
        auto callbacks = io.Callbacks();
        const auto utf8Path = input.SourcePath.generic_u8string();
        const auto* scene = aiImportFileEx(std::string(utf8Path.begin(), utf8Path.end()).c_str(),
                                           aiProcess_Triangulate | aiProcess_GenSmoothNormals |
                                               aiProcess_ConvertToLeftHanded | aiProcess_ValidateDataStructure,
                                           &callbacks);
        const std::unique_ptr<const aiScene, decltype(&aiReleaseImport)> owner(scene, aiReleaseImport);
        if (scene && scene->mRootNode)
        {
            ReadMeshNode(*scene, *scene->mRootNode, aiMatrix4x4(), input, limit);
        }
        if (input.Geometry.empty() && input.Error.empty())
        {
            input.Error = "Mesh contains no triangles";
        }
        for (const auto& file : importedFiles)
        {
            if (file != input.SourcePath)
            {
                input.SourceDependencies.push_back({file, MeshDependencyRevision(file)});
            }
        }
    }

    bool IsVirtualGeometryThumbnail(const std::filesystem::path& path)
    {
        auto extension = path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char letter) {
            return static_cast<char>(std::tolower(letter));
        });
        return extension == ".vgmesh" || extension == ".vgp2";
    }

    struct VirtualGeometryThumbnailBudget
    {
        uint64_t MetadataBytes = 16ull * 1024 * 1024;
        size_t References = 64;
        size_t RootPages = 64;
        size_t Vertices = 600000;
    };

    void ReadVirtualGeometryThumbnail(ThumbnailPrepared& input, size_t limit, VirtualGeometryThumbnailBudget& budget)
    {
        if (!budget.References || !budget.RootPages || budget.Vertices < 3 || limit < 3)
        {
            input.Error = "Virtual geometry exceeds thumbnail budget";
            return;
        }
        --budget.References;
        limit = std::min(limit, budget.Vertices);

        VirtualGeometryPageCache::PageManifest manifest;
        if (!VirtualGeometryPageCache::Open(input.SourcePath, manifest, input.Error, &budget.MetadataBytes))
        {
            return;
        }
        auto& roots = manifest.Metadata.Roots;
        const auto& clusters = manifest.Metadata.Clusters;
        const auto byPage = [&](uint32_t a, uint32_t b) { return clusters[a].PageIndex < clusters[b].PageIndex; };
        if (!std::is_sorted(roots.begin(), roots.end(), byPage))
        {
            std::stable_sort(roots.begin(), roots.end(), byPage);
        }
        size_t pageCount = 0, vertexCount = 0;
        uint32_t lastPage = UINT32_MAX;
        for (uint32_t root : roots)
        {
            const auto& cluster = clusters[root];
            if (cluster.PageIndex != lastPage)
            {
                ++pageCount;
                lastPage = cluster.PageIndex;
            }
            const size_t count = size_t(cluster.TriangleCount) * 3;
            if (pageCount > budget.RootPages || count > limit - vertexCount)
            {
                input.Error = "Virtual geometry exceeds thumbnail root page or vertex budget";
                return;
            }
            vertexCount += count;
        }

        std::vector<uint8_t> page(VirtualGeometryPages::PageBytes);
        std::vector<StaticModelVertex> vertices;
        std::vector<uint32_t> indices;
        vertices.reserve(64);
        indices.reserve(124 * 3);
        std::vector<StaticModelVertex> geometry;
        geometry.reserve(vertexCount);
        lastPage = UINT32_MAX;
        for (uint32_t root : roots)
        {
            const auto& cluster = clusters[root];
            if (cluster.PageIndex != lastPage)
            {
                --budget.RootPages;
                if (!VirtualGeometryPageCache::ReadPage(manifest, cluster.PageIndex, page, input.Error))
                {
                    return;
                }
                lastPage = cluster.PageIndex;
            }
            vertices.clear();
            indices.clear();
            budget.Vertices -= size_t(cluster.TriangleCount) * 3;
            if (!AppendVirtualGeometryCluster(cluster, page, vertices, indices))
            {
                input.Error = "Invalid virtual geometry thumbnail index";
                return;
            }
            for (const auto& vertex : vertices)
            {
                const auto finite = [](FXMVECTOR value) { return !XMVector4IsNaN(value) && !XMVector4IsInfinite(value); };
                if (!finite(XMLoadFloat3(&vertex.Position)) || !finite(XMLoadFloat3(&vertex.Normal)) ||
                    !finite(XMLoadFloat2(&vertex.TexCoord)) || !finite(XMLoadFloat4(&vertex.Diffuse)))
                {
                    input.Error = "Non-finite virtual geometry thumbnail vertex";
                    return;
                }
            }
            for (uint32_t index : indices)
            {
                geometry.push_back(vertices[index]);
            }
        }
        // Like standalone VG import, the page container supplies geometry and vertex colors, not material textures.
        input.Geometry = std::move(geometry);
        auto& part = input.MeshParts.emplace_back();
        part.VertexCount = static_cast<UINT>(vertexCount);
        part.UseVertexColor = true;
    }

    void ReadThumbnailGeometry(ThumbnailPrepared& input, size_t limit, VirtualGeometryThumbnailBudget& budget)
    {
        if (IsVirtualGeometryThumbnail(input.SourcePath))
        {
            ReadVirtualGeometryThumbnail(input, limit, budget);
        }
        else
        {
            ImportThumbnailMesh(input, limit);
        }
    }

    std::filesystem::path PrefabMeshPath(ThumbnailPrepared& prefab, const std::string& reference)
    {
        if (reference.empty())
        {
            return {};
        }
        auto path = std::filesystem::u8path(reference);
        if (path.is_relative())
        {
            std::error_code error;
            if (!std::filesystem::is_regular_file(path, error))
            {
                const auto fallback = (prefab.SourcePath.parent_path() / path).lexically_normal();
                const auto preferred = std::filesystem::absolute(path, error);
                if (!error && preferred.lexically_normal() != fallback)
                {
                    // A restored project-relative file wins over the fallback. Record its absence
                    // even if it appears during preparation; a leftover .meta still contributes.
                    prefab.SourceDependencies.emplace_back(
                        preferred, ThumbnailRenderer::SourceRevision(preferred.wstring() + L".meta"));
                }
                return fallback;
            }
            path = std::filesystem::absolute(path);
        }
        return path.lexically_normal();
    }

    bool TransformPrefabVertices(std::vector<StaticModelVertex>& vertices, DirectX::FXMMATRIX matrix)
    {
        const float determinant = XMVectorGetX(XMMatrixDeterminant(matrix));
        if (!std::isfinite(determinant) || determinant == 0.0f)
        {
            return false;
        }
        const auto normalMatrix = XMMatrixTranspose(XMMatrixInverse(nullptr, matrix));
        for (auto& vertex : vertices)
        {
            const auto position = XMVector3TransformCoord(XMLoadFloat3(&vertex.Position), matrix);
            const auto normal = XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&vertex.Normal), normalMatrix));
            if (XMVector3IsNaN(position) || XMVector3IsInfinite(position) || XMVector3IsNaN(normal) ||
                XMVector3IsInfinite(normal))
            {
                return false;
            }
            XMStoreFloat3(&vertex.Position, position);
            XMStoreFloat3(&vertex.Normal, normal);
        }
        if (determinant < 0.0f)
        {
            for (size_t i = 0; i + 2 < vertices.size(); i += 3)
            {
                std::swap(vertices[i + 1], vertices[i + 2]);
            }
        }
        return true;
    }

    XMMATRIX ReadPrefabThumbnailTransform(Json::Value& record)
    {
        TransformComponent transform{};
        SceneFile::Archive archive(SceneFile::Mode::Read, record["transform"]);
        SceneFile::Visit(archive, transform);
        return TransformMath::World(transform);
    }

    void ReadPrefabPrimitive(ThumbnailPrepared& part, Json::Value& record, size_t limit, ThumbnailPrepared& prefab)
    {
        if (!record["mesh"].isObject())
        {
            return;
        }
        MeshComponent mesh{};
        SceneFile::Archive meshArchive(SceneFile::Mode::Read, record["mesh"]);
        SceneFile::Visit(meshArchive, mesh);
        if (mesh.IsEnvironment)
        {
            return; // Sky geometry should not dominate the preview bounds.
        }
        if (mesh.PrimitiveType != 0)
        {
            const PrimitiveSettings settings{mesh.PrimitiveRadius, mesh.PrimitiveHeight, mesh.PrimitiveWidth,
                                             mesh.PrimitiveDepth, mesh.PrimitiveSegments, mesh.PrimitiveRings,
                                             mesh.PrimitiveFaceDivisions};
            auto vertices = PrimitiveGeometry::BuildPrimitiveVertices(static_cast<ObjectType>(mesh.PrimitiveType),
                                                                       static_cast<Color>(mesh.PrimitiveColor), settings);
            if (vertices.size() <= limit)
            {
                part.Geometry.reserve(vertices.size());
                for (const auto& vertex : vertices)
                {
                    part.Geometry.push_back({vertex.Pos, vertex.Normal, vertex.Tex, vertex.Color});
                }
            }
        }
        else if (record["meshVertices"].isObject() && record["meshVertices"]["data"].isString())
        {
            const auto& payload = record["meshVertices"];
            const auto encoded = payload["data"].asString();
            constexpr size_t stride = 12 * sizeof(float);
            std::vector<uint8_t> bytes;
            if (payload.get("floatsPerVertex", 12).asInt() != 12 || encoded.size() > (limit * stride + 2) / 3 * 4 ||
                !SceneFile::DecodeBase64(encoded, bytes) || bytes.size() % (3 * stride) != 0 ||
                bytes.size() / stride > limit)
            {
                return;
            }
            part.Geometry.reserve(bytes.size() / stride);
            for (size_t i = 0; i < bytes.size(); i += stride)
            {
                std::array<float, 12> f{};
                std::memcpy(f.data(), bytes.data() + i, stride);
                part.Geometry.push_back({{f[0], f[1], f[2]}, {f[3], f[4], f[5]}, {f[6], f[7]},
                                         {f[8], f[9], f[10], f[11]}});
            }
        }
        if (!part.Geometry.empty())
        {
            auto& surface = part.MeshParts.emplace_back();
            surface.VertexCount = static_cast<UINT>(part.Geometry.size());
            if (record["material"].isObject())
            {
                MaterialComponent material{};
                SceneFile::Archive archive(SceneFile::Mode::Read, record["material"]);
                SceneFile::Visit(archive, material);
                surface.Material.BaseColor = {material.BaseColor.x, material.BaseColor.y,
                                              material.BaseColor.z, material.BaseColor.w};
                surface.Material.Metallic = material.Metallic;
                surface.Material.Roughness = material.Roughness;
                surface.Textures[0].Path = PrefabMeshPath(prefab, material.TexturePath);
                surface.Textures[1].Path = PrefabMeshPath(prefab, material.NormalMapPath);
            }
        }
    }

    void ReadPrefabThumbnail(ThumbnailPrepared& input, VirtualGeometryThumbnailBudget& budget)
    {
        constexpr size_t maxFileBytes = 48 * 1024 * 1024;
        constexpr size_t maxVertices = 600000;
        std::error_code error;
        if (std::filesystem::file_size(input.SourcePath, error) > maxFileBytes || error)
        {
            input.Error = "Unreadable prefab or prefab exceeds thumbnail file budget";
            return;
        }
        Json::Value prefab;
        Json::CharReaderBuilder reader;
        std::ifstream stream(input.SourcePath, std::ios::binary);
        if (!stream || !Json::parseFromStream(reader, stream, &prefab, &input.Error) ||
            !PrefabFormat::Validate(prefab, input.Error))
        {
            if (input.Error.empty()) input.Error = "Unreadable prefab";
            return;
        }
        const auto root = prefab["root"].asUInt();
        XMMATRIX center = XMMatrixIdentity();
        for (auto& record : prefab["entities"])
        {
            if (record["id"].asUInt() == root)
            {
                center = XMMatrixTranslationFromVector(XMVectorNegate(ReadPrefabThumbnailTransform(record).r[3]));
                break;
            }
        }
        // A prefab stores each entity's world transform, not parent-local TRS.
        // Shift all records together, then use the usual mesh-preview camera fit.
        for (auto& record : prefab["entities"])
        {
            ThumbnailPrepared part;
            for (const char* component : {"staticModel", "animationModel"})
            {
                const auto& model = static_cast<const Json::Value&>(record)[component];
                if (model.isObject() && model["path"].isString() && !model["path"].asString().empty())
                {
                    part.SourcePath = PrefabMeshPath(input, model["path"].asString());
                    break;
                }
            }
            const size_t limit = maxVertices - input.Geometry.size();
            if (!part.SourcePath.empty())
            {
                part.AllowBorrow = false;
                input.SourceDependencies.push_back({part.SourcePath, MeshDependencyRevision(part.SourcePath)});
                ReadThumbnailGeometry(part, limit, budget);
                for (auto& dependency : part.SourceDependencies)
                {
                    input.SourceDependencies.push_back(std::move(dependency));
                }
            }
            else
            {
                ReadPrefabPrimitive(part, record, limit, input);
            }
            if (!part.Error.empty() || part.Geometry.empty() ||
                !TransformPrefabVertices(part.Geometry, ReadPrefabThumbnailTransform(record) * center))
            {
                continue;
            }
            for (auto& surface : part.MeshParts)
            {
                surface.FirstVertex += static_cast<UINT>(input.Geometry.size());
                input.MeshParts.push_back(std::move(surface));
            }
            input.Geometry.insert(input.Geometry.end(), part.Geometry.begin(), part.Geometry.end());
        }
        if (input.Geometry.empty())
        {
            input.Error = "Prefab contains no supported preview geometry";
        }
    }

    std::shared_ptr<ThumbnailGpuImage> Upload(ThumbnailSourceImage& source, bool alias)
    {
        auto image = std::make_shared<ThumbnailGpuImage>();
        if (!source.Borrowed || alias)
        {
            image->Descriptor = EditorDescriptors::Allocate();
            if (!image->Descriptor)
            {
                return {};
            }
        }
        if (source.Borrowed)
        {
            const auto description = source.Borrowed->GetDesc();
            if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.DepthOrArraySize != 1 ||
                description.SampleDesc.Count != 1 || description.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
            {
                return {};
            }
            image->Resource = source.Borrowed;
            image->Width = static_cast<UINT>(description.Width);
            image->Height = description.Height;
            image->BorrowedDescriptor =
                CD3DX12_GPU_DESCRIPTOR_HANDLE(FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart(),
                                              source.BorrowedDescriptor, FrameConstants::GetCbvIncrementSize());
            if (!alias)
            {
                return image;
            }
        }
        else
        {
            if (!source.Decoded)
            {
                return {};
            }
            const auto* decoded = source.Decoded->GetImage(0, 0, 0);
            image->Width = static_cast<UINT>(decoded->width);
            image->Height = static_cast<UINT>(decoded->height);
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto description = CD3DX12_RESOURCE_DESC::Tex2D(decoded->format, image->Width, image->Height, 1, 1);
            auto* device = GraphicsDevice::GetDevice();
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                       D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                       IID_PPV_ARGS(&image->Resource))))
            {
                return {};
            }
            const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto uploadSize = GetRequiredIntermediateSize(image->Resource.Get(), 0, 1);
            const auto uploadDescription = CD3DX12_RESOURCE_DESC::Buffer(uploadSize);
            if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDescription,
                                                       D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                       IID_PPV_ARGS(&image->Upload))))
            {
                return {};
            }
            D3D12_SUBRESOURCE_DATA data{decoded->pixels, static_cast<LONG_PTR>(decoded->rowPitch),
                                        static_cast<LONG_PTR>(decoded->slicePitch)};
            image->Bytes = device->GetResourceAllocationInfo(0, 1, &description).SizeInBytes +
                           device->GetResourceAllocationInfo(0, 1, &uploadDescription).SizeInBytes;
            Retain(image); // コマンドがアップロード元や転送先を参照した後の失敗経路も含む。
            if (!UpdateSubresources(GraphicsDevice::GetCommandList(), image->Resource.Get(), image->Upload.Get(), 0, 0,
                                    1, &data))
            {
                return {};
            }
            auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(image->Resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            GraphicsDevice::GetCommandList()->ResourceBarrier(1, &barrier);
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = image->Resource->GetDesc().Format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = image->Resource->GetDesc().MipLevels;
        if (source.Borrowed)
        {
            srv.Texture2D.MostDetailedMip = TextureManager::GetTextureResidentMip(source.BorrowedDescriptor);
            srv.Texture2D.MipLevels -= srv.Texture2D.MostDetailedMip;
            // シェーダー可視ヒープは CopyDescriptors のコピー元として読めない。
            GraphicsDevice::GetDevice()->CreateShaderResourceView(image->Resource.Get(), &srv, image->Descriptor->Cpu);
            TextureManager::TouchTexture(source.BorrowedDescriptor);
        }
        else
        {
            GraphicsDevice::GetDevice()->CreateShaderResourceView(image->Resource.Get(), &srv, image->Descriptor->Cpu);
        }
        image->SubmissionFence = GraphicsDevice::GetPendingSubmissionFence();
        return image;
    }
} // 名前空間

uint64_t ThumbnailRenderer::SourceRevision(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return 0;
    }
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error)
    {
        return 0;
    }
    const auto bytes = std::filesystem::file_size(path, error);
    return error ? 0 : Combine(static_cast<uint64_t>(time.time_since_epoch().count()), bytes);
}

std::filesystem::path ThumbnailRenderer::CachePath(AssetHandle handle)
{
    return CachePaths::Directory("Thumbnails") / ThumbnailCacheFileName(handle);
}

ThumbnailPrepared ThumbnailRenderer::Prepare(ThumbnailPrepared input)
{
    if (!input.Error.empty())
    {
        return input;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    struct ComScope
    {
        bool Owned;

        ~ComScope()
        {
            if (Owned)
            {
                CoUninitialize();
            }
        }
    } scope{SUCCEEDED(com)};

    const auto cachePath = CachePath(input.Handle);
    input.BaseKey = Combine(Combine(input.Key, ThumbnailGeneratorVersion), input.Size);
    if (input.Type == AssetType::Niagara)
    {
        // Invalidate the former material-sphere cache for VFX assets only.
        input.BaseKey = Combine(input.BaseKey, 0x4e49414741524103ull);
    }
    // Older manifests with external references may only list the fallback path.
    // Keep existing cache hits for self-contained prefabs and non-prefab assets.
    const auto manifestBaseKey = [type = input.Type, base = input.BaseKey](const auto& dependencies) {
        return type == AssetType::Prefab && !dependencies.empty() ? Combine(base, 0x5052454641420001ull) : base;
    };
    // Older mixed-prefab manifests may list the source but still omit its VG geometry in the image.
    const bool vgMesh = input.Type == AssetType::Mesh && IsVirtualGeometryThumbnail(input.SourcePath);
    const auto geometryManifestBaseKey = [&](const auto& dependencies) {
        const auto key = manifestBaseKey(dependencies);
        const bool prefabWithVG = input.Type == AssetType::Prefab &&
                                  std::any_of(dependencies.begin(), dependencies.end(), [](const auto& dependency) {
                                      return IsVirtualGeometryThumbnail(dependency.first);
                                  });
        return vgMesh || prefabWithVG ? Combine(key, 0x5647503200000001ull) : key;
    };
    const bool geometry = input.Type == AssetType::Mesh || input.Type == AssetType::Prefab;
    const auto loadCachedImage = [&]() {
        auto cached = std::make_unique<DirectX::ScratchImage>();
        DirectX::TexMetadata metadata;
        if (TextureCacheStorage::Load(cachePath, metadata, *cached, false) &&
            metadata.dimension == DirectX::TEX_DIMENSION_TEXTURE2D && metadata.arraySize == 1 &&
            !metadata.IsCubemap() && metadata.width <= input.Size && metadata.height <= input.Size)
        {
            input.Cached = true;
            input.Textures[0].Borrowed.Reset();
            input.Textures[0].Decoded = std::move(cached);
            return true;
        }
        return false;
    };
    if (geometry && input.UseDiskCache && !input.BypassDiskCache)
    {
        std::ifstream stream(cachePath.wstring() + L".key");
        ThumbnailManifest manifest;
        if (manifest.Read(stream) &&
            manifest.Matches(geometryManifestBaseKey(manifest.Dependencies), input.SourcePath, MeshDependencyRevision) &&
            loadCachedImage())
        {
            input.BaseKey = manifest.BaseKey;
            input.Key = manifest.Key;
            input.SourceDependencies = std::move(manifest.Dependencies);
            return input;
        }
    }

    VirtualGeometryThumbnailBudget vgBudget;
    if (input.Type == AssetType::Mesh)
    {
        ReadThumbnailGeometry(input, static_cast<size_t>(-1), vgBudget);
    }
    else if (input.Type == AssetType::Prefab)
    {
        ReadPrefabThumbnail(input, vgBudget);
    }
    for (auto& part : input.MeshParts)
    {
        for (auto& texture : part.Textures)
        {
            if (!texture.Path.empty())
            {
                input.SourceDependencies.push_back({texture.Path, MeshDependencyRevision(texture.Path)});
            }
        }
    }
    input.BaseKey = geometryManifestBaseKey(input.SourceDependencies);
    auto key = input.BaseKey;
    for (auto& texture : input.Textures)
    {
        key = Combine(key, SourceRevision(texture.Path));
        key = Combine(key, SourceRevision(texture.Path.wstring() + L".meta"));
    }
    for (const auto& dependency : input.SourceDependencies)
    {
        key = Combine(key, dependency.second);
    }
    input.Key = key;
    uint64_t cachedKey = 0;
    std::ifstream manifest(cachePath.string() + ".key");
    if (!geometry && input.UseDiskCache && !input.BypassDiskCache &&
        !(input.Type == AssetType::Texture && input.Textures[0].Borrowed) && manifest >> cachedKey && cachedKey == key)
    {
        if (loadCachedImage())
        {
            return input;
        }
    }
    if (input.Type == AssetType::Noise)
    {
        ProcStudio::TextureParams definition;
        if (!NoiseSerializer::Load(input.SourcePath, definition, input.Error))
        {
            return input;
        }
        input.Noise[0] = ProcStudio::MakeTextureGpuParams(definition);
        input.Noise[0].Width = 1;
    }
    if (input.Type == AssetType::Niagara)
    {
        input.EffectFrame = NiagaraRenderer::PrepareThumbnail(input.SourcePath, input.Error);
    }
    for (size_t slot = 0; slot < input.Textures.size(); ++slot)
    {
        auto& texture = input.Textures[slot];
        if (AssetRegistry::Classify(texture.Path) == AssetType::Noise)
        {
            const int channel = slot == 0 ? 0 : slot == 1 ? 1 : slot == 5 ? 2 : -1;
            ProcStudio::TextureParams definition;
            if (channel < 0 || !NoiseSerializer::Load(texture.Path, definition, input.Error))
            {
                if (input.Error.empty())
                {
                    input.Error = "Unsupported .noise material slot";
                }
                return input;
            }
            input.Noise[channel] = ProcStudio::MakeTextureGpuParams(definition);
            input.Noise[channel].Width = 1;
        }
        else if (!geometry &&
                 !Decode(texture, input.Type == AssetType::Texture ? input.Size : 256, input.Error))
        {
            return input;
        }
    }
    for (auto& part : input.MeshParts)
    {
        for (auto& texture : part.Textures)
        {
            if (!Decode(texture, 256, input.Error))
            {
                return input;
            }
        }
    }
    return input;
}

ThumbnailPrepared ThumbnailRenderer::PreparePreview(ThumbnailPrepared input)
{
    if (input.Type == AssetType::Niagara)
    {
        return input;
    }
    try
    {
        input.Preview = std::make_shared<ThumbnailPreviewContext>();
        if (!input.PreviewDescriptor || !input.Preview->Initialize(input.Size, input.PreviewDescriptor->Index))
        {
            input.Error = "Failed to initialize thumbnail preview";
            return input;
        }
        std::array<int, static_cast<size_t>(MaterialTextureSlot::Count)> descriptors;
        descriptors.fill(-1);
        std::vector<ThumbnailPreviewPart> parts;
        for (const auto& part : input.MeshParts)
        {
            parts.push_back(
                {MaterialManager::BuildPreviewBinding(part.Material, descriptors), part.FirstVertex, part.VertexCount,
                 part.UseVertexColor});
        }
        const auto material = MaterialManager::BuildPreviewBinding(input.Material, descriptors);
        if (!input.Preview->PreparePipelines(material, parts))
        {
            input.Error = "Failed to prepare thumbnail pipelines";
        }
    }
    catch (const std::exception& error)
    {
        // Return the lease even on failure so the UI thread retires its descriptor.
        input.Error = error.what();
    }
    catch (...)
    {
        input.Error = "Unexpected thumbnail preparation failure";
    }
    return input;
}

std::shared_ptr<ThumbnailGpuImage> ThumbnailRenderer::Generate(ThumbnailPrepared& input)
{
    if (!input.Error.empty())
    {
        return {};
    }
    if (input.Type == AssetType::Texture || input.Cached)
    {
        return Upload(input.Textures[0], false);
    }
    if (input.Type == AssetType::Niagara)
    {
        if (!input.EffectFrame)
        {
            return {};
        }
        auto result = NiagaraRenderer::RenderThumbnail(*input.EffectFrame, input.Size,
                                                       std::move(input.PreviewDescriptor));
        if (result)
        {
            Retain(result);
        }
        return result;
    }
    auto result = std::make_shared<ThumbnailGpuImage>();
    result->Descriptor = std::move(input.PreviewDescriptor);
    result->Preview = std::move(input.Preview);
    if (!result->Descriptor || !result->Preview)
    {
        return {};
    }
    result->Resource = result->Preview->GetTarget();
    const auto initialPreviewBytes = result->Preview->MemoryBytes();
    result->Bytes = initialPreviewBytes;
    Retain(result);
    std::array<int, static_cast<size_t>(MaterialTextureSlot::Count)> descriptors{-1, -1, -1, -1, -1, -1};
    std::unordered_map<std::string, std::shared_ptr<ThumbnailGpuImage>> textureImages;
    const auto uploadDependency = [&](ThumbnailSourceImage& source) {
        const auto key = source.IdentityKey();
        if (const auto found = textureImages.find(key); !key.empty() && found != textureImages.end())
        {
            return found->second;
        }
        auto image = Upload(source, true);
        if (image)
        {
            if (!key.empty())
            {
                textureImages.emplace(key, image);
            }
            result->Bytes += image->Bytes;
            result->Dependencies.push_back(image);
        }
        return image;
    };
    if (input.Type == AssetType::Material)
    {
        for (size_t slot = 0; slot < input.Textures.size(); ++slot)
        {
            auto& source = input.Textures[slot];
            if (source.Path.empty() || AssetRegistry::Classify(source.Path) == AssetType::Noise)
            {
                continue;
            }
            auto texture = uploadDependency(source);
            if (!texture || !texture->Descriptor)
            {
                return {};
            }
            descriptors[slot] = static_cast<int>(texture->Descriptor->Index);
        }
    }
    std::vector<ThumbnailPreviewPart> parts;
    for (auto& part : input.MeshParts)
    {
        std::array<int, static_cast<size_t>(MaterialTextureSlot::Count)> textureDescriptors{-1, -1, -1, -1, -1, -1};
        for (size_t slot = 0; slot < part.Textures.size(); ++slot)
        {
            auto& source = part.Textures[slot];
            if (source.Path.empty() && !source.Decoded && source.Encoded.empty())
            {
                continue;
            }
            auto texture = uploadDependency(source);
            if (!texture || !texture->Descriptor)
            {
                return {};
            }
            textureDescriptors[slot] = static_cast<int>(texture->Descriptor->Index);
        }
        parts.push_back({MaterialManager::BuildPreviewBinding(part.Material, textureDescriptors), part.FirstVertex,
                         part.VertexCount, part.UseVertexColor});
    }
    auto material = MaterialManager::BuildPreviewBinding(input.Material, descriptors);
    material.Noise = input.Noise;
    if (!result->Preview->Render(material, input.Geometry, parts))
    {
        return {};
    }
    result->Resource = result->Preview->GetTarget();
    result->Width = result->Height = input.Size;
    result->Bytes = result->Bytes - initialPreviewBytes + result->Preview->MemoryBytes();
    result->SubmissionFence = GraphicsDevice::GetPendingSubmissionFence();
    return result;
}

bool ThumbnailRenderer::BeginReadback(const std::shared_ptr<ThumbnailGpuImage>& image)
{
    const auto description = image->Resource->GetDesc();
    UINT64 bytes = 0;
    GraphicsDevice::GetDevice()->GetCopyableFootprints(&description, 0, 1, 0, &image->Footprint, nullptr, nullptr,
                                                       &bytes);
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(bytes);
    if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                                    D3D12FixBufferState(&heap, &buffer, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                                    IID_PPV_ARGS(&image->Readback))))
    {
        return false;
    }
    image->Bytes += GraphicsDevice::GetDevice()->GetResourceAllocationInfo(0, 1, &buffer).SizeInBytes;
    auto* commands = GraphicsDevice::GetCommandList();
    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(
        image->Resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->ResourceBarrier(1, &barrier);
    const CD3DX12_TEXTURE_COPY_LOCATION source(image->Resource.Get(), 0);
    const CD3DX12_TEXTURE_COPY_LOCATION destination(image->Readback.Get(), image->Footprint);
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
    image->SubmissionFence = GraphicsDevice::GetPendingSubmissionFence();
    return true;
}

std::future<void> ThumbnailRenderer::SaveCache(const ThumbnailPrepared& input,
                                               const std::shared_ptr<ThumbnailGpuImage>& image)
{
    const auto path = CachePath(input.Handle);
    const auto key = input.Key;
    ThumbnailManifest manifest{input.BaseKey, input.Key, input.SourceDependencies, input.SourcePath};
    return std::async(
        std::launch::async, [path, key, image, mesh = input.Type == AssetType::Mesh || input.Type == AssetType::Prefab,
                             manifest = std::move(manifest)] {
            DirectX::ScratchImage pixels;
            if (FAILED(pixels.Initialize2D(image->Resource->GetDesc().Format, image->Width, image->Height, 1, 1)))
            {
                return;
            }
            const auto* target = pixels.GetImage(0, 0, 0);
            uint8_t* source = nullptr;
            D3D12_RANGE read{0, static_cast<SIZE_T>(image->Readback->GetDesc().Width)};
            if (FAILED(image->Readback->Map(0, &read, reinterpret_cast<void**>(&source))))
            {
                return;
            }
            for (UINT row = 0; row < image->Height; ++row)
            {
                memcpy(target->pixels + row * target->rowPitch,
                       source + image->Footprint.Offset + row * image->Footprint.Footprint.RowPitch, target->rowPitch);
            }
            const D3D12_RANGE noWrite{0, 0};
            image->Readback->Unmap(0, &noWrite);
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            if (error)
            {
                return;
            }
            if (!TextureCacheStorage::Store(path, pixels))
            {
                return;
            }
            std::string message;
            std::ostringstream metadata;
            if (mesh)
            {
                manifest.Write(metadata);
            }
            else
            {
                metadata << key;
            }
            WriteAssetFile(path.string() + ".key", metadata.str(), message);
        });
}

void ThumbnailRenderer::Collect()
{
    const auto completed = GraphicsDevice::GetCompletedFence();
    std::erase_if(inFlight, [completed](const auto& item) {
        return item.Fence <= completed;
    });
}

uint64_t ThumbnailRenderer::InFlightBytes()
{
    uint64_t bytes = 0;
    for (const auto& item : inFlight)
    {
        bytes += item.Image->Bytes;
    }
    return bytes;
}

void ThumbnailRenderer::Shutdown()
{
    inFlight.clear();
}

