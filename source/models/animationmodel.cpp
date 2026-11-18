#include "pch.h"
#include "animationmath.h"

using namespace AnimationMath;
#include "animationmodel.h"
#include "pmxloader.h"
#include "texturemanager.h"
#include "graphicsdevice.h"
#include "shaderpipelines.h"
#include "psomanager.h"
#include "materialpartresolver.h"
#include "material.h"
#include "modelimportutils.h"
#include "modelmapimport.h"
#include "vmdikbinding.h"
#include "toonoutlinebuilder.h"
#include "../../External/meshoptimizer/src/meshoptimizer.h"
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <cmath>
#include <limits>
#include "frameconstants.h"

static bool CreateLodIndexBuffer(ID3D12Device* device, const vector<unsigned int>& indices,
                                 ComPtr<ID3D12Resource>& resource, D3D12_INDEX_BUFFER_VIEW& view)
{
    if (!device || indices.empty())
    {
        return false;
    }

    const UINT byteSize = static_cast<UINT>(indices.size() * sizeof(unsigned int));
    const D3D12_RESOURCE_DESC description = CD3DX12_RESOURCE_DESC::Buffer(byteSize);
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_COMMON,
                                               nullptr, IID_PPV_ARGS(&resource))))
    {
        return false;
    }

    UINT64 uploadSize = 0;
    device->GetCopyableFootprints(&description, 0, 1, 0, nullptr, nullptr, nullptr, &uploadSize);
    ComPtr<ID3D12Resource> upload = TextureManager::AcquireUploadBuffer(device, uploadSize);
    if (!upload)
    {
        resource.Reset();
        return false;
    }

    const bool batchMode = TextureManager::IsBatchLoading();
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commandList;
    if (batchMode)
    {
        commandList = TextureManager::GetBatchCommandList();
    }
    else
    {
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                             IID_PPV_ARGS(&commandList))))
        {
            TextureManager::ReleaseUploadBuffer(upload, uploadSize);
            resource.Reset();
            return false;
        }
    }
    if (!commandList)
    {
        TextureManager::ReleaseUploadBuffer(upload, uploadSize);
        resource.Reset();
        return false;
    }

    const auto toCopy = CD3DX12_RESOURCE_BARRIER::Transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON,
                                                             D3D12_RESOURCE_STATE_COPY_DEST);
    commandList->ResourceBarrier(1, &toCopy);
    D3D12_SUBRESOURCE_DATA data{};
    data.pData = indices.data();
    data.RowPitch = byteSize;
    data.SlicePitch = byteSize;
    UpdateSubresources(commandList.Get(), resource.Get(), upload.Get(), 0, 0, 1, &data);
    const auto ready = CD3DX12_RESOURCE_BARRIER::Transition(resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                            D3D12_RESOURCE_STATE_INDEX_BUFFER);
    commandList->ResourceBarrier(1, &ready);

    if (!batchMode && !TextureManager::ExecuteCommandListAndSync(commandList.Get()))
    {
        TextureManager::ReleaseUploadBuffer(upload, uploadSize);
        resource.Reset();
        return false;
    }
    TextureManager::ReleaseUploadBuffer(upload, uploadSize, batchMode);

    view.BufferLocation = resource->GetGPUVirtualAddress();
    view.Format = DXGI_FORMAT_R32_UINT;
    view.SizeInBytes = byteSize;
    return true;
}

static string DecodeAsciiFixedString(const char* data, size_t length)
{
    size_t byteCount = 0;
    while (byteCount < length && data[byteCount] != '\0')
    {
        ++byteCount;
    }
    return string(data, byteCount);
}

static string DecodeShiftJisFixedString(const char* data, size_t length)
{
    size_t byteCount = 0;
    while (byteCount < length && data[byteCount] != '\0')
    {
        ++byteCount;
    }
    if (byteCount == 0)
    {
        return {};
    }

    int wideLength = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, data, static_cast<int>(byteCount), nullptr, 0);
    if (wideLength <= 0)
    {
        wideLength = MultiByteToWideChar(932, 0, data, static_cast<int>(byteCount), nullptr, 0);
    }
    if (wideLength <= 0)
    {
        return string(data, byteCount);
    }

    wstring wideText(static_cast<size_t>(wideLength), L'\0');
    MultiByteToWideChar(932, 0, data, static_cast<int>(byteCount), wideText.data(), wideLength);

    const int utf8Length = WideCharToMultiByte(CP_UTF8, 0, wideText.data(), wideLength, nullptr, 0, nullptr, nullptr);
    if (utf8Length <= 0)
    {
        return string(data, byteCount);
    }

    string utf8Text(static_cast<size_t>(utf8Length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wideText.data(), wideLength, utf8Text.data(), utf8Length, nullptr, nullptr);
    return utf8Text;
}

template <typename T> static bool ReadBinary(ifstream& stream, T& value)
{
    return static_cast<bool>(stream.read(reinterpret_cast<char*>(&value), sizeof(T)));
}

template <size_t N> static bool ReadBinaryArray(ifstream& stream, array<char, N>& value)
{
    return static_cast<bool>(stream.read(value.data(), static_cast<streamsize>(value.size())));
}

static uint64_t GetRemainingBytes(ifstream& stream)
{
    const streampos current = stream.tellg();
    if (current < 0)
    {
        return 0;
    }

    stream.seekg(0, ios::end);
    const streampos end = stream.tellg();
    stream.seekg(current, ios::beg);
    if (end < current)
    {
        return 0;
    }
    return static_cast<uint64_t>(end - current);
}

static bool ReadOptionalSectionCount(ifstream& stream, uint32_t& count, const char* sectionName, const char* fileName)
{
    const uint64_t remainingBytes = GetRemainingBytes(stream);
    if (remainingBytes == 0)
    {
        count = 0;
        return true;
    }
    if (remainingBytes < sizeof(uint32_t))
    {
        Debug::Log("ERROR: VMD %s count is truncated: %s\n", sectionName, fileName);
        return false;
    }
    return ReadBinary(stream, count);
}

static bool SkipBinaryBytes(ifstream& stream, uint64_t byteCount, const char* sectionName, const char* fileName)
{
    if (GetRemainingBytes(stream) < byteCount)
    {
        Debug::Log("ERROR: VMD %s data is truncated: %s\n", sectionName, fileName);
        return false;
    }

    stream.seekg(static_cast<streamoff>(byteCount), ios::cur);
    return static_cast<bool>(stream);
}

static float NormalizeVmdInterpolationByte(unsigned char value)
{
    return clamp(static_cast<float>(value) / 127.0f, 0.0f, 1.0f);
}

static float GetYFromXOnBezier(float x, const XMFLOAT2& p1, const XMFLOAT2& p2, uint8_t iterationCount)
{
    x = clamp(x, 0.0f, 1.0f);
    if (fabsf(p1.x - p1.y) < 0.0001f && fabsf(p2.x - p2.y) < 0.0001f)
    {
        return x;
    }

    float t = x;
    const float k0 = 1.0f + 3.0f * p1.x - 3.0f * p2.x;
    const float k1 = 3.0f * p2.x - 6.0f * p1.x;
    const float k2 = 3.0f * p1.x;

    for (uint8_t i = 0; i < iterationCount; ++i)
    {
        const float ft = k0 * t * t * t + k1 * t * t + k2 * t - x;
        if (fabsf(ft) <= 0.00001f)
        {
            break;
        }
        t = clamp(t - ft / 2.0f, 0.0f, 1.0f);
    }

    const float r = 1.0f - t;
    return t * t * t + 3.0f * t * t * r * p2.y + 3.0f * t * r * r * p1.y;
}

static aiVector3D ConvertVmdPositionToAssimpLeftHanded(const aiVector3D& position)
{
    return aiVector3D(position.x, position.y, position.z);
}

static aiQuaternion ConvertVmdRotationToAssimpLeftHanded(aiQuaternion rotation)
{

    rotation.Normalize();
    return rotation;
}

static void NormalizeBoneInfluences(GpuSkinVertex& gpuVertex, DeformVertex& deformVertex)
{
    float totalWeight = 0.0f;
    for (int i = 0; i < 4; ++i)
    {
        if (gpuVertex.BoneWeights[i] < 0.0f)
        {
            gpuVertex.BoneWeights[i] = 0.0f;
        }
        totalWeight += gpuVertex.BoneWeights[i];
    }

    if (totalWeight <= 0.000001f)
    {
        deformVertex.BoneNum = 0;
        for (int i = 0; i < 4; ++i)
        {
            gpuVertex.BoneIndices[i] = 0;
            gpuVertex.BoneWeights[i] = 0.0f;
            deformVertex.BoneName[i].clear();
            deformVertex.BoneWeight[i] = 0.0f;
        }
        return;
    }

    const float invTotalWeight = 1.0f / totalWeight;
    for (int i = 0; i < 4; ++i)
    {
        gpuVertex.BoneWeights[i] *= invTotalWeight;
        deformVertex.BoneWeight[i] *= invTotalWeight;
    }
}

static void FindMeshNodes(const aiNode* node, vector<const aiNode*>& meshNodes)
{
    for (unsigned int i = 0; i < node->mNumMeshes; ++i)
    {
        const unsigned int meshIndex = node->mMeshes[i];
        if (meshIndex < meshNodes.size() && !meshNodes[meshIndex])
        {
            meshNodes[meshIndex] = node;
        }
    }
    for (unsigned int i = 0; i < node->mNumChildren; ++i)
    {
        FindMeshNodes(node->mChildren[i], meshNodes);
    }
}

static aiMatrix4x4 GetBoneOffsetMatrixOrFallback(const aiScene* scene, const aiBone* bone,
                                                  const aiMatrix4x4* meshBindGlobal)
{
    const aiMatrix4x4 identity = MakeAiIdentityMatrix();
    if (!bone)
    {
        return identity;
    }

    const bool hasImportedOffset = IsUsableSkinningMatrix(bone->mOffsetMatrix);
    if (hasImportedOffset && !meshBindGlobal)
    {
        return bone->mOffsetMatrix;
    }

    aiMatrix4x4 bindGlobalMatrix = identity;
    if (scene && FindNodeGlobalMatrix(scene->mRootNode, bone->mName.C_Str(), identity, bindGlobalMatrix))
    {
        if (hasImportedOffset)
        {
            const float meshDeterminant = meshBindGlobal->Determinant();
            const float skinnedDeterminant = (bindGlobalMatrix * bone->mOffsetMatrix).Determinant();
            if (!isfinite(meshDeterminant) || !isfinite(skinnedDeterminant) ||
                meshDeterminant == 0.0f || skinnedDeterminant == 0.0f ||
                (meshDeterminant < 0.0f) == (skinnedDeterminant < 0.0f))
            {
                return bone->mOffsetMatrix;
            }
        }

        // A reflected FBX joint needs an inverse bind that maps back to the mesh's bind transform.
        aiMatrix4x4 fallbackOffset = bindGlobalMatrix;
        fallbackOffset.Inverse();
        if (meshBindGlobal)
        {
            fallbackOffset *= *meshBindGlobal;
        }
        if (IsUsableSkinningMatrix(fallbackOffset))
        {
            return fallbackOffset;
        }
    }

    return hasImportedOffset ? bone->mOffsetMatrix : identity;
}

void AnimationModelResource::CreateBone(aiNode* node)
{
    string name = node->mName.C_Str();
    if (node->mParent)
    {
        m_BoneParentMap[name] = node->mParent->mName.C_Str();
    }
    if (m_BoneIndexMap.find(name) == m_BoneIndexMap.end())
    {
        uint32_t idx = (uint32_t)m_BoneNames.size();
        m_BoneNames.push_back(name);
        m_BoneIndexMap[name] = idx;
        const aiMatrix4x4 identity = MakeAiIdentityMatrix();
        Bone bone{};
        bone.Matrix = identity;
        bone.BindLocalMatrix = node->mTransformation;
        bone.AnimationMatrix = node->mTransformation;
        bone.OffsetMatrix = identity;
        m_Bone.emplace(name, bone);
    }

    for (unsigned int n = 0; n < node->mNumChildren; n++)
    {
        CreateBone(node->mChildren[n]);
    }
}

bool AnimationModelResource::Load(const char* fileName, ID3D12Device* device, bool isConvert)
{
    Uninit();
    m_pDevice = device;
    m_SourceModelPath = fileName;
    m_SourceConvert = isConvert;

    const filesystem::path modelPath = ModelPathFromUtf8(fileName);
    const string extension = ModelPathLowerExtension(modelPath);
    const bool isPmxModel = extension == ".pmx";
    m_IsPmxModel = isPmxModel;
    PmxModel pmxModel{};
    vector<vector<uint32_t>> pmxMeshVertexIndices{};

    if (isPmxModel)
    {
        if (!LoadPmxModel(fileName, pmxModel))
        {
            return false;
        }

        m_AiScene = CreatePmxGeneratedScene(pmxModel, pmxMeshVertexIndices);
        m_OwnsGeneratedAiScene = true;
        if (!m_AiScene)
        {
            Debug::Log("ERROR: Failed to generate PMX animation model scene: %s\n", fileName);
            return false;
        }
    }
    else
    {
        unsigned int flags =
            aiProcessPreset_TargetRealtime_MaxQuality & ~(aiProcess_CalcTangentSpace | aiProcess_ValidateDataStructure);
        if (isConvert)
        {
            flags |= aiProcess_ConvertToLeftHanded;
        }
        m_AiScene = ImportModelScene(fileName, flags, true);
        m_OwnsGeneratedAiScene = false;
        if (!m_AiScene)
        {
            Debug::Log("ERROR: Failed to load animation model: %s (%s)\n", fileName, aiGetErrorString());
            return false;
        }
    }
    vector<unsigned int> triangleMeshes;
    for (unsigned int i = 0; i < m_AiScene->mNumMeshes; ++i)
    {
        const aiMesh* mesh = m_AiScene->mMeshes[i];
        for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        {
            if (mesh->mFaces[f].mNumIndices == 3)
            {
                triangleMeshes.push_back(i);
                break;
            }
        }
    }
    if (triangleMeshes.empty())
    {
        Debug::Log("ERROR: Animated model has no triangles: %s\n", fileName);
        return false;
    }
    m_MorphSourceMeshes = triangleMeshes;
    m_Meshes.resize(triangleMeshes.size());
    m_DeformVertex.resize(triangleMeshes.size());
    m_GpuSkinVertices.resize(triangleMeshes.size());
    m_BaseGpuSkinVertices.resize(triangleMeshes.size());
    m_TeoGpuSkinVertices.resize(triangleMeshes.size());
    m_TeoGpuSkinVerticesByMode.resize(triangleMeshes.size());

    CreateBone(m_AiScene->mRootNode);
    m_PmxAppendConstraints.clear();
    m_PmxIkConstraints.clear();
    m_PmxBaseVertices.clear();
    m_PmxBaseNormals.clear();
    m_PmxBaseTexCoords.clear();
    m_PmxMorphs.clear();
    m_PmxMorphIndexMap.clear();
    m_PmxRigidBodies.clear();
    m_PmxJoints.clear();
    if (isPmxModel)
    {
        PopulatePmxAnimationMetadata(pmxModel, m_PmxAppendConstraints, m_PmxIkConstraints, m_PmxBaseVertices,
                                     m_PmxBaseNormals, m_PmxBaseTexCoords, m_PmxMorphs, m_PmxMorphIndexMap);
        m_PmxRigidBodies = pmxModel.RigidBodies;
        m_PmxJoints = pmxModel.Joints;
    }

    const string dirPath = ModelPathToUtf8(modelPath.parent_path());
    bool hasVertices = false;
    unordered_map<uint32_t, aiMatrix4x4> firstSkinningOffsets;
    vector<const aiNode*> fbxMeshNodes;
    if (extension == ".fbx")
    {
        fbxMeshNodes.resize(m_AiScene->mNumMeshes);
        FindMeshNodes(m_AiScene->mRootNode, fbxMeshNodes);
    }

    for (unsigned int m = 0; m < triangleMeshes.size(); ++m)
    {
        const unsigned int sourceMeshIndex = triangleMeshes[m];
        aiMesh* mesh = m_AiScene->mMeshes[sourceMeshIndex];
        const aiNode* meshNode = fbxMeshNodes.empty() ? nullptr : fbxMeshNodes[sourceMeshIndex];
        aiMatrix4x4 meshBindGlobal = MakeAiIdentityMatrix();
        for (const aiNode* node = meshNode; node; node = node->mParent)
        {
            meshBindGlobal = node->mTransformation * meshBindGlobal;
        }
        m_Meshes[m].TextureIndex = ResolveMeshTextureIndex(mesh, fileName, dirPath);
        m_Meshes[m].MaterialIndex = static_cast<int>(mesh->mMaterialIndex);
        m_Meshes[m].MeshName = mesh->mName.C_Str();

        aiColor3D diffuse(1.0f, 1.0f, 1.0f);
        float opacity = 1.0f;
        aiString materialName;
        if (mesh->mMaterialIndex < m_AiScene->mNumMaterials)
        {
            auto* material = m_AiScene->mMaterials[mesh->mMaterialIndex];
            material->Get(AI_MATKEY_NAME, materialName);
            material->Get(AI_MATKEY_COLOR_DIFFUSE, diffuse);
            material->Get(AI_MATKEY_OPACITY, opacity);
        }
        // 名前は上で取得済み。部位 ID と意味フラグを 1 回の走査で求める（マテリアル名の再取得を省く）。
        float materialPartId = 10.0f;
        if (mesh->mMaterialIndex < m_AiScene->mNumMaterials)
        {
            MeshSemanticInfo semantic =
                ResolveMeshSemantics(materialName.C_Str(), mesh->mName.C_Str(), mesh->mMaterialIndex);
            materialPartId = semantic.MaterialPartId;
            m_Meshes[m].SemanticFlags = semantic.Flags;
            m_Meshes[m].SemanticKey = std::move(semantic.Key);
        }
        m_Meshes[m].MaterialName = materialName.C_Str();
        m_Meshes[m].MaterialPartId = materialPartId;
        m_Meshes[m].DefaultToonOutlineEnabled = materialPartId != 3.0f;
        const XMFLOAT4 meshDiffuse(diffuse.r, diffuse.g, diffuse.b, materialPartId);

        m_GpuSkinVertices[m].resize(mesh->mNumVertices);
        for (unsigned int v = 0; v < mesh->mNumVertices; v++)
        {
            GpuSkinVertex& gv = m_GpuSkinVertices[m][v];
            gv.Position = XMFLOAT3(mesh->mVertices[v].x, mesh->mVertices[v].y, mesh->mVertices[v].z);
            if (mesh->HasNormals())
            {
                gv.Normal = XMFLOAT3(mesh->mNormals[v].x, mesh->mNormals[v].y, mesh->mNormals[v].z);
            }
            else
            {
                gv.Normal = XMFLOAT3(0.0f, 1.0f, 0.0f);
            }

            hasVertices = true;

            const auto texCoords = mesh->mTextureCoords[0];
            if (texCoords)
            {
                gv.TexCoord = XMFLOAT2(texCoords[v].x, texCoords[v].y);
            }
            else
            {
                gv.TexCoord = XMFLOAT2(0.0f, 0.0f);
            }
            gv.Diffuse = meshDiffuse;
            for (int i = 0; i < m_kMAX_BONE_INFLUENCES; ++i)
            {
                gv.BoneIndices[i] = 0;
                gv.BoneWeights[i] = 0.0f;
            }
            if (isPmxModel)
            {
                ApplyPmxVertexDeformData(pmxModel, pmxMeshVertexIndices, sourceMeshIndex, v, gv);
            }
        }

        m_DeformVertex[m].resize(mesh->mNumVertices);
        for (unsigned int v = 0; v < mesh->mNumVertices; v++)
        {
            auto& deform = m_DeformVertex[m][v];
            deform.Position = mesh->mVertices[v];
            if (mesh->HasNormals())
            {
                deform.Normal = mesh->mNormals[v];
            }
            else
            {
                deform.Normal = aiVector3D(0.0f, 1.0f, 0.0f);
            }
            deform.BoneNum = 0;
            for (int i = 0; i < m_kMAX_BONE_INFLUENCES; ++i)
            {
                deform.BoneName[i].clear();
                deform.BoneWeight[i] = 0.0f;
            }
        }

        struct PendingBoneWeight
        {
            uint32_t BoneIndex = 0;
            float Weight = 0.0f;
            string BoneName{};
        };

        vector<vector<PendingBoneWeight>> pendingBoneWeights(mesh->mNumVertices);

        for (unsigned int b = 0; b < mesh->mNumBones; b++)
        {
            aiBone* bone = mesh->mBones[b];
            const string boneName = bone->mName.C_Str();

            auto boneIt = m_Bone.find(boneName);
            if (boneIt == m_Bone.end())
            {
                uint32_t idx = (uint32_t)m_BoneNames.size();
                if (idx >= m_kMAX_BONES - m_AdditionalSkinningOffsets.size())
                {
                    Debug::Log("ERROR: Animated model exceeds the skinning matrix limit: %s\n", fileName);
                    return false;
                }
                m_BoneNames.push_back(boneName);
                m_BoneIndexMap[boneName] = idx;

                const aiMatrix4x4 identity = MakeAiIdentityMatrix();
                Bone fallbackBone{};
                fallbackBone.Matrix = identity;
                fallbackBone.BindLocalMatrix = identity;
                fallbackBone.AnimationMatrix = fallbackBone.BindLocalMatrix;
                fallbackBone.OffsetMatrix = identity;
                boneIt = m_Bone.emplace(boneName, fallbackBone).first;
            }

            auto it = m_BoneIndexMap.find(boneName);
            uint32_t boneIdx;
            if ((it != m_BoneIndexMap.end()))
            {
                boneIdx = it->second;
            }
            else
            {
                boneIdx = 0;
            }
            const uint32_t skeletonIndex = boneIdx;
            const aiMatrix4x4 offset =
                GetBoneOffsetMatrixOrFallback(m_AiScene, bone, meshNode ? &meshBindGlobal : nullptr);
            auto [first, inserted] = firstSkinningOffsets.try_emplace(skeletonIndex, offset);
            if (inserted)
            {
                boneIt->second.OffsetMatrix = offset;
            }
            else if (!first->second.Equal(offset))
            {
                const auto extra = std::find_if(m_AdditionalSkinningOffsets.begin(), m_AdditionalSkinningOffsets.end(),
                    [&](const SkinningOffset& entry) { return entry.BoneName == boneName && entry.Offset.Equal(offset); });
                const size_t extraIndex = std::distance(m_AdditionalSkinningOffsets.begin(), extra);
                if (m_BoneNames.size() + extraIndex >= m_kMAX_BONES)
                {
                    Debug::Log("ERROR: Animated model exceeds the skinning matrix limit: %s\n", fileName);
                    return false;
                }
                // Allocate from the end so imported skeleton indices stay stable.
                boneIdx = m_kMAX_BONES - 1 - static_cast<uint32_t>(extraIndex);
                if (extra == m_AdditionalSkinningOffsets.end())
                {
                    m_AdditionalSkinningOffsets.push_back({boneName, offset});
                }
            }

            for (unsigned int w = 0; w < bone->mNumWeights; w++)
            {
                const aiVertexWeight weight = bone->mWeights[w];
                if (weight.mVertexId >= mesh->mNumVertices || weight.mWeight <= 0.0f)
                {
                    continue;
                }
                pendingBoneWeights[weight.mVertexId].push_back({boneIdx, weight.mWeight, boneName});
            }
        }

        auto hasInfluence = [&](unsigned int vertexIndex) -> bool {
            return vertexIndex < pendingBoneWeights.size() && !pendingBoneWeights[vertexIndex].empty();
        };

        for (int pass = 0; pass < 8; ++pass)
        {
            bool changed = false;
            for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
            {
                const aiFace& face = mesh->mFaces[f];
                if (face.mNumIndices < 3)
                {
                    continue;
                }

                for (unsigned int i = 0; i < face.mNumIndices; ++i)
                {
                    const unsigned int vertexIndex = face.mIndices[i];
                    if (vertexIndex >= mesh->mNumVertices || hasInfluence(vertexIndex))
                    {
                        continue;
                    }

                    for (unsigned int j = 0; j < face.mNumIndices; ++j)
                    {
                        const unsigned int neighborIndex = face.mIndices[j];
                        if (neighborIndex >= mesh->mNumVertices || neighborIndex == vertexIndex)
                        {
                            continue;
                        }

                        if (hasInfluence(neighborIndex))
                        {
                            pendingBoneWeights[vertexIndex] = pendingBoneWeights[neighborIndex];
                            changed = true;
                            break;
                        }
                    }
                }
            }

            if (!changed)
            {
                break;
            }
        }

        size_t zeroWeightVerticesFixedByNearest = 0;
        size_t zeroWeightVerticesFallbackToRoot = 0;
        uint32_t wholeMeshFallbackBoneIndex = 0;
        if (m_BoneIndexMap.count("センター"))
        {
            wholeMeshFallbackBoneIndex = m_BoneIndexMap["センター"];
        }
        else if (m_BoneIndexMap.count("全ての親"))
        {
            wholeMeshFallbackBoneIndex = m_BoneIndexMap["全ての親"];
        }

        for (unsigned int v = 0; v < mesh->mNumVertices; ++v)
        {
            if (hasInfluence(v))
            {
                continue;
            }

            const aiVector3D& position = mesh->mVertices[v];
            float bestDistanceSq = numeric_limits<float>::max();
            int bestVertex = -1;

            for (unsigned int n = 0; n < mesh->mNumVertices; ++n)
            {
                if (!hasInfluence(n))
                {
                    continue;
                }

                const aiVector3D diff = mesh->mVertices[n] - position;
                const float distanceSq = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                if (distanceSq < bestDistanceSq)
                {
                    bestDistanceSq = distanceSq;
                    bestVertex = static_cast<int>(n);
                }
            }

            if (bestVertex >= 0)
            {
                pendingBoneWeights[v] = pendingBoneWeights[static_cast<unsigned int>(bestVertex)];
                ++zeroWeightVerticesFixedByNearest;
            }
            else
            {

                pendingBoneWeights[v].push_back({wholeMeshFallbackBoneIndex, 1.0f, "<whole-mesh-fallback>"});
                ++zeroWeightVerticesFallbackToRoot;
            }
        }

        if (zeroWeightVerticesFixedByNearest > 0 || zeroWeightVerticesFallbackToRoot > 0)
        {
            Debug::Log("Zero-weight vertices repaired: mesh=%u name='%s' nearest=%zu wholeMeshFallback=%zu\n", m,
                       mesh->mName.C_Str(), zeroWeightVerticesFixedByNearest, zeroWeightVerticesFallbackToRoot);
        }

        for (unsigned int v = 0; v < mesh->mNumVertices; ++v)
        {
            auto& influences = pendingBoneWeights[v];
            sort(influences.begin(), influences.end(), [](const PendingBoneWeight& lhs, const PendingBoneWeight& rhs) {
                return lhs.Weight > rhs.Weight;
            });

            const int influenceCount = min<int>(m_kMAX_BONE_INFLUENCES, static_cast<int>(influences.size()));
            m_DeformVertex[m][v].BoneNum = influenceCount;
            for (int i = 0; i < influenceCount; ++i)
            {
                m_DeformVertex[m][v].BoneWeight[i] = influences[i].Weight;
                m_DeformVertex[m][v].BoneName[i] = influences[i].BoneName;
                m_GpuSkinVertices[m][v].BoneIndices[i] = influences[i].BoneIndex;
                m_GpuSkinVertices[m][v].BoneWeights[i] = influences[i].Weight;
            }

            NormalizeBoneInfluences(m_GpuSkinVertices[m][v], m_DeformVertex[m][v]);
        }

        {
            vector<unsigned int> indices;
            indices.reserve(static_cast<size_t>(mesh->mNumFaces) * 3);
            for (unsigned int f = 0; f < mesh->mNumFaces; f++)
            {
                const aiFace& face = mesh->mFaces[f];
                if (face.mNumIndices != 3)
                {
                    continue;
                }
                if (face.mIndices[0] >= mesh->mNumVertices || face.mIndices[1] >= mesh->mNumVertices ||
                    face.mIndices[2] >= mesh->mNumVertices)
                {
                    Debug::Log("ERROR: Animated mesh %u has an invalid vertex index in face %u: %s\n",
                               sourceMeshIndex, f, fileName);
                    return false;
                }
                indices.insert(indices.end(), face.mIndices, face.mIndices + 3);
            }
            if (!indices.empty() && !m_GpuSkinVertices[m].empty())
            {
                meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(),
                                            m_GpuSkinVertices[m].size());
                meshopt_optimizeOverdraw(indices.data(), indices.data(), indices.size(),
                                         reinterpret_cast<const float*>(m_GpuSkinVertices[m].data()),
                                         m_GpuSkinVertices[m].size(), sizeof(GpuSkinVertex), 1.05f);
            }
            const UINT indexBufferSize = sizeof(unsigned int) * (UINT)indices.size();

            D3D12_RESOURCE_DESC ibDesc = CD3DX12_RESOURCE_DESC::Buffer(indexBufferSize);
            CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
            HRESULT hr = m_pDevice->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &ibDesc,
                                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                            IID_PPV_ARGS(&m_Meshes[m].IndexBuffer));
            if (FAILED(hr))
            {
                Debug::Log("ERROR: Failed to create DEFAULT index buffer for animated mesh\n");
                return false;
            }

            UINT64 uploadBufferSize = 0;
            m_pDevice->GetCopyableFootprints(&ibDesc, 0, 1, 0, nullptr, nullptr, nullptr, &uploadBufferSize);
            ComPtr<ID3D12Resource> uploadBuffer = TextureManager::AcquireUploadBuffer(m_pDevice, uploadBufferSize);
            if (!uploadBuffer)
            {
                Debug::Log("ERROR: Failed to acquire upload buffer for animated mesh indices\n");
                return false;
            }

            ComPtr<ID3D12CommandAllocator> cmdAlloc;
            ComPtr<ID3D12GraphicsCommandList> cmdList;
            const bool batchMode = TextureManager::IsBatchLoading();
            if (batchMode)
            {
                cmdList = TextureManager::GetBatchCommandList();
                if (!cmdList)
                {
                    TextureManager::ReleaseUploadBuffer(uploadBuffer, uploadBufferSize);
                    Debug::Log("ERROR: Batch command list is not initialized (anim index)\n");
                    return false;
                }
            }
            else
            {
                hr = m_pDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmdAlloc));
                if (FAILED(hr))
                {
                    TextureManager::ReleaseUploadBuffer(uploadBuffer, uploadBufferSize);
                    Debug::Log("ERROR: CreateCommandAllocator failed (anim index)\n");
                    return false;
                }
                hr = m_pDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmdAlloc.Get(), nullptr,
                                                  IID_PPV_ARGS(&cmdList));
                if (FAILED(hr))
                {
                    TextureManager::ReleaseUploadBuffer(uploadBuffer, uploadBufferSize);
                    Debug::Log("ERROR: CreateCommandList failed (anim index)\n");
                    return false;
                }
            }

            auto toCopyDest = CD3DX12_RESOURCE_BARRIER::Transition(
                m_Meshes[m].IndexBuffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            cmdList->ResourceBarrier(1, &toCopyDest);

            D3D12_SUBRESOURCE_DATA ibData{};
            ibData.pData = indices.data();
            ibData.RowPitch = indexBufferSize;
            ibData.SlicePitch = ibData.RowPitch;

            UpdateSubresources(cmdList.Get(), m_Meshes[m].IndexBuffer.Get(), uploadBuffer.Get(), 0, 0, 1, &ibData);

            auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(
                m_Meshes[m].IndexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_INDEX_BUFFER);
            cmdList->ResourceBarrier(1, &barrier);

            if (!batchMode)
            {
                if (!TextureManager::ExecuteCommandListAndSync(cmdList.Get()))
                {
                    TextureManager::ReleaseUploadBuffer(uploadBuffer, uploadBufferSize);
                    Debug::Log("ERROR: Failed to execute and sync command list (anim index)\n");
                    return false;
                }
            }

            TextureManager::ReleaseUploadBuffer(uploadBuffer, uploadBufferSize, batchMode);

            m_Meshes[m].IndexBufferView.BufferLocation = m_Meshes[m].IndexBuffer->GetGPUVirtualAddress();
            m_Meshes[m].IndexBufferView.Format = DXGI_FORMAT_R32_UINT;
            m_Meshes[m].IndexBufferView.SizeInBytes = indexBufferSize;
            m_Meshes[m].IndexCount = (UINT)indices.size();

            constexpr float lodRatios[MeshData::LodCount - 1] = {0.50f, 0.20f};
            constexpr float lodErrors[MeshData::LodCount - 1] = {0.01f, 0.035f};
            for (UINT lodIndex = 0; lodIndex < MeshData::LodCount - 1; ++lodIndex)
            {
                const size_t targetCount =
                    max<size_t>(3, (static_cast<size_t>(indices.size() * lodRatios[lodIndex]) / 3) * 3);
                vector<unsigned int> lodIndices(indices.size());
                const size_t resultCount = meshopt_simplify(
                    lodIndices.data(), indices.data(), indices.size(),
                    reinterpret_cast<const float*>(m_GpuSkinVertices[m].data()), m_GpuSkinVertices[m].size(),
                    sizeof(GpuSkinVertex), targetCount, lodErrors[lodIndex], meshopt_SimplifyRegularize);
                if (resultCount >= indices.size() || resultCount < 3)
                {
                    continue;
                }
                lodIndices.resize(resultCount);
                meshopt_optimizeVertexCache(lodIndices.data(), lodIndices.data(), lodIndices.size(),
                                            m_GpuSkinVertices[m].size());
                if (CreateLodIndexBuffer(m_pDevice, lodIndices, m_Meshes[m].LodIndexBuffers[lodIndex],
                                         m_Meshes[m].LodIndexBufferViews[lodIndex]))
                {
                    m_Meshes[m].LodIndexCounts[lodIndex] = static_cast<UINT>(resultCount);
                }
            }

            for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
            {
                vector<unsigned int> teoIndices;
                BuildTeoMesh(m_GpuSkinVertices[m], indices, m_TeoGpuSkinVerticesByMode[m][mode], teoIndices,
                             static_cast<ToonOutlineMeshMode>(mode));
                if (m_TeoGpuSkinVerticesByMode[m][mode].empty() || teoIndices.empty())
                {
                    continue;
                }

                const UINT teoIndexBufferSize = sizeof(unsigned int) * (UINT)teoIndices.size();
                D3D12_RESOURCE_DESC teoIbDesc = CD3DX12_RESOURCE_DESC::Buffer(teoIndexBufferSize);
                HRESULT teoHr = m_pDevice->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &teoIbDesc,
                                                                   D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                                   IID_PPV_ARGS(&m_Meshes[m].TeoIndexBuffers[mode]));
                if (FAILED(teoHr))
                {
                    Debug::Log("ERROR: Failed to create DEFAULT TEO index buffer for animated mesh\n");
                    return false;
                }

                UINT64 teoUploadBufferSize = 0;
                m_pDevice->GetCopyableFootprints(&teoIbDesc, 0, 1, 0, nullptr, nullptr, nullptr, &teoUploadBufferSize);
                ComPtr<ID3D12Resource> teoUploadBuffer =
                    TextureManager::AcquireUploadBuffer(m_pDevice, teoUploadBufferSize);
                if (!teoUploadBuffer)
                {
                    Debug::Log("ERROR: Failed to acquire upload buffer for animated TEO mesh indices\n");
                    return false;
                }

                ComPtr<ID3D12CommandAllocator> teoCmdAlloc;
                ComPtr<ID3D12GraphicsCommandList> teoCmdList;
                const bool teoBatchMode = TextureManager::IsBatchLoading();
                if (teoBatchMode)
                {
                    teoCmdList = TextureManager::GetBatchCommandList();
                    if (!teoCmdList)
                    {
                        TextureManager::ReleaseUploadBuffer(teoUploadBuffer, teoUploadBufferSize);
                        Debug::Log("ERROR: Batch command list is not initialized (anim TEO index)\n");
                        return false;
                    }
                }
                else
                {
                    teoHr =
                        m_pDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&teoCmdAlloc));
                    if (FAILED(teoHr))
                    {
                        TextureManager::ReleaseUploadBuffer(teoUploadBuffer, teoUploadBufferSize);
                        Debug::Log("ERROR: CreateCommandAllocator failed (anim TEO index)\n");
                        return false;
                    }
                    teoHr = m_pDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, teoCmdAlloc.Get(), nullptr,
                                                         IID_PPV_ARGS(&teoCmdList));
                    if (FAILED(teoHr))
                    {
                        TextureManager::ReleaseUploadBuffer(teoUploadBuffer, teoUploadBufferSize);
                        Debug::Log("ERROR: CreateCommandList failed (anim TEO index)\n");
                        return false;
                    }
                }

                auto teoToCopyDest =
                    CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].TeoIndexBuffers[mode].Get(),
                                                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
                teoCmdList->ResourceBarrier(1, &teoToCopyDest);

                D3D12_SUBRESOURCE_DATA teoIbData{};
                teoIbData.pData = teoIndices.data();
                teoIbData.RowPitch = teoIndexBufferSize;
                teoIbData.SlicePitch = teoIbData.RowPitch;
                UpdateSubresources(teoCmdList.Get(), m_Meshes[m].TeoIndexBuffers[mode].Get(), teoUploadBuffer.Get(), 0,
                                   0, 1, &teoIbData);

                auto teoBarrier = CD3DX12_RESOURCE_BARRIER::Transition(m_Meshes[m].TeoIndexBuffers[mode].Get(),
                                                                       D3D12_RESOURCE_STATE_COPY_DEST,
                                                                       D3D12_RESOURCE_STATE_INDEX_BUFFER);
                teoCmdList->ResourceBarrier(1, &teoBarrier);

                if (!teoBatchMode)
                {
                    if (!TextureManager::ExecuteCommandListAndSync(teoCmdList.Get()))
                    {
                        TextureManager::ReleaseUploadBuffer(teoUploadBuffer, teoUploadBufferSize);
                        Debug::Log("ERROR: Failed to execute and sync command list (anim TEO index)\n");
                        return false;
                    }
                }

                TextureManager::ReleaseUploadBuffer(teoUploadBuffer, teoUploadBufferSize, teoBatchMode);
                m_Meshes[m].TeoIndexBufferViews[mode].BufferLocation =
                    m_Meshes[m].TeoIndexBuffers[mode]->GetGPUVirtualAddress();
                m_Meshes[m].TeoIndexBufferViews[mode].Format = DXGI_FORMAT_R32_UINT;
                m_Meshes[m].TeoIndexBufferViews[mode].SizeInBytes = teoIndexBufferSize;
                m_Meshes[m].TeoIndexCounts[mode] = (UINT)teoIndices.size();
                m_Meshes[m].TeoVertexCounts[mode] = (UINT)m_TeoGpuSkinVerticesByMode[m][mode].size();

                if (mode == static_cast<int>(ToonOutlineMeshMode::Balanced))
                {
                    m_TeoGpuSkinVertices[m] = m_TeoGpuSkinVerticesByMode[m][mode];
                    m_Meshes[m].TeoIndexBuffer = m_Meshes[m].TeoIndexBuffers[mode];
                    m_Meshes[m].TeoIndexBufferView = m_Meshes[m].TeoIndexBufferViews[mode];
                    m_Meshes[m].TeoIndexCount = m_Meshes[m].TeoIndexCounts[mode];
                    m_Meshes[m].TeoVertexCount = m_Meshes[m].TeoVertexCounts[mode];
                }
            }
        }

        m_Meshes[m].VertexCount = mesh->mNumVertices;
        m_BaseGpuSkinVertices[m] = m_GpuSkinVertices[m];
    }

    m_ResourceMap.Clear();
    for (const auto& bone : m_BoneIndexMap)
    {
        m_ResourceMap.Add(ModelResourceMap::Bones, bone.first, bone.second);
    }
    LoadImportedMorphs(modelPath);
    ModelMapImport::AddMaterials(m_ResourceMap, m_AiScene);
    ModelMapImport::AddMeshes(m_ResourceMap, m_Meshes);
    ConfigureVmdRetargeting(fileName);
    if (!m_ResourceMap.Persist(modelPath, isConvert ? "animated|left-handed|v1" : "animated|raw|v1"))
    {
        Debug::Log("WARNING: Model map cache could not be saved: %s\n", fileName);
    }

    BuildPmxVertexMeshMap();
    InvalidateVmdRuntimeCache();
    InvalidatePmxRuntimeCache();

    UpdateBindPoseBoneMatrix(m_AiScene->mRootNode, MakeAiIdentityMatrix());
    if (hasVertices)
    {
        XMFLOAT3 minPos = {FLT_MAX, FLT_MAX, FLT_MAX};
        XMFLOAT3 maxPos = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (const auto& vertices : m_GpuSkinVertices)
        {
            for (const auto& vertex : vertices)
            {
                const aiVector3D position(vertex.Position.x, vertex.Position.y, vertex.Position.z);
                aiVector3D posed{};
                float totalWeight = 0.0f;
                for (int i = 0; i < m_kMAX_BONE_INFLUENCES; ++i)
                {
                    const float weight = vertex.BoneWeights[i];
                    if (weight <= 0.0f)
                    {
                        continue;
                    }
                    const uint32_t index = vertex.BoneIndices[i];
                    aiMatrix4x4 matrix = MakeAiIdentityMatrix();
                    if (index < m_BoneNames.size())
                    {
                        matrix = m_Bone.at(m_BoneNames[index]).Matrix;
                    }
                    else if (index < m_kMAX_BONES && m_kMAX_BONES - 1 - index < m_AdditionalSkinningOffsets.size())
                    {
                        const auto& entry = m_AdditionalSkinningOffsets[m_kMAX_BONES - 1 - index];
                        matrix = m_Bone.at(entry.BoneName).WorldMatrix * entry.Offset;
                    }
                    posed += (IsUsableSkinningMatrix(matrix) ? matrix * position : position) * weight;
                    totalWeight += weight;
                }
                posed = totalWeight > 0.0f ? posed / totalWeight : position;
                minPos = {min(minPos.x, posed.x), min(minPos.y, posed.y), min(minPos.z, posed.z)};
                maxPos = {max(maxPos.x, posed.x), max(maxPos.y, posed.y), max(maxPos.z, posed.z)};
            }
        }
        m_AabbCenter.x = (minPos.x + maxPos.x) * 0.5f;
        m_AabbCenter.y = (minPos.y + maxPos.y) * 0.5f;
        m_AabbCenter.z = (minPos.z + maxPos.z) * 0.5f;
        m_AabbExtents.x = (maxPos.x - minPos.x) * 0.5f;
        m_AabbExtents.y = (maxPos.y - minPos.y) * 0.5f;
        m_AabbExtents.z = (maxPos.z - minPos.z) * 0.5f;
    }

    if (!CreateGpuSkinningBuffers(device))
    {
        Debug::Log("ERROR: Failed to create GPU skinning buffers for model: %s\n", fileName);
        return false;
    }

    WriteBoneMatricesToBuffer();

    return true;
}

// 読み込んだ VMD アニメーションを ACL で圧縮し、トラックを登録する（DX12_USE_ACL_ANIMATION=1 のときだけ）。
// 失敗（誤差が許容を超えるなど）したら、従来の元のキーフレームからのサンプリングをそのまま使う。
void AnimationModelResource::BuildVmdAclClip(const string& animationName)
{
    m_VmdAclClips.erase(animationName);
    if (!ACLCompression::IsEnabled())
    {
        return;
    }
    const auto found = m_VmdAnimations.find(animationName);
    if (found == m_VmdAnimations.end())
    {
        return;
    }
    string error;
    auto clip = ACLCompression::BuildAndRegister(found->second, error);
    if (!clip)
    {
        Debug::Log("ACL: keeping legacy VMD sampling (%s): %s\n", animationName.c_str(), error.c_str());
        return;
    }
    Debug::Log("ACL: compressed VMD animation %s (%zu bytes, ratio %.3f)\n", animationName.c_str(),
               clip->GetCompressedSize(), clip->GetCompressionRatio());
    m_VmdAclClips[animationName] = move(clip);
}

bool AnimationModelResource::LoadAnimation(const char* fileName, const char* name)
{
    const filesystem::path animPath = ModelPathFromUtf8(fileName);
    if (!filesystem::exists(animPath))
    {
        Debug::Log("ERROR: Animation file not found: %s\n", fileName);
        return false;
    }

    if (ModelPathLowerExtension(animPath) == ".vmd")
    {
        if (!LoadVmdAnimation(fileName, name))
        {
            return false;
        }
        m_AnimationSourcePaths[name ? name : ""] = fileName;
        return true;
    }

    const aiScene* anim = ImportModelScene(fileName, m_SourceConvert ? aiProcess_ConvertToLeftHanded : 0, true);
    if (!anim)
    {
        Debug::Log("ERROR: Failed to load animation: %s (%s)\n", fileName, aiGetErrorString());
        return false;
    }

    if (!anim->HasAnimations())
    {
        Debug::Log("ERROR: Animation file has no animation tracks: %s (meshes=%u, materials=%u)\n", fileName,
                   anim->mNumMeshes, anim->mNumMaterials);
        ReleaseModelScene(anim);
        return false;
    }

    string animationName;
    if (name)
    {
        animationName = name;
    }
    else
    {
        animationName = "";
    }
    const auto previous = m_Animation.find(animationName);
    if (previous != m_Animation.end())
    {
        m_AclClips.clear();
        ReleaseModelScene(previous->second);
    }
    m_Animation[animationName] = anim;
    m_NodeAnimChannelCache.clear();
    m_AnimationSourcePaths[animationName] = fileName;
    m_VmdAclClips.erase(animationName); // 登録を解除してから、キー列を捨てる
    m_VmdAnimations.erase(animationName);
    ++m_VmdAnimationsVersion;
    InvalidateVmdRuntimeCache();
    return true;
}

bool AnimationModelResource::LoadVmdAnimation(const char* fileName, const char* name)
{
    VmdAnimation animation{};
    if (!LoadVmdAnimationFile(fileName, animation))
    {
        return false;
    }

    // VMD bone keys use MMD's left-handed coordinates. Match the imported model.
    if (!m_IsPmxModel && !m_SourceConvert)
    {
        for (auto& track : animation.BoneTracks)
        {
            for (auto& key : track.second)
            {
                key.Position.z = -key.Position.z;
                key.Rotation.x = -key.Rotation.x;
                key.Rotation.y = -key.Rotation.y;
            }
        }
    }

    if (animation.BoneTracks.empty() && animation.MorphTracks.empty() && animation.IkTracks.empty())
    {
        Debug::Log("ERROR: VMD has no bone, morph, or IK tracks: %s (motions=%u, morphs=%u, ikFrames=%u)\n", fileName,
                   animation.MotionCount, animation.MorphCount, animation.IkCount);
        return false;
    }

    size_t matchedTrackCount = 0;
    for (const auto& pair : animation.BoneTracks)
    {
        const auto* indices = m_ResourceMap.Find(ModelResourceMap::Vmd, pair.first);
        if (m_Bone.find(pair.first) != m_Bone.end() || (indices && indices->size() == 1))
        {
            ++matchedTrackCount;
        }
    }
    size_t matchedMorphTrackCount = 0;
    for (const auto& pair : animation.MorphTracks)
    {
        if (m_PmxMorphIndexMap.find(pair.first) != m_PmxMorphIndexMap.end())
        {
            ++matchedMorphTrackCount;
        }
    }

    string animationName;
    if (name)
    {
        animationName = name;
    }
    else
    {
        animationName = "";
    }
    m_VmdAclClips.erase(animationName); // 古いキー列の登録を解除する
    m_VmdAnimations[animationName] = move(animation);
    ++m_VmdAnimationsVersion;
    BuildVmdAclClip(animationName);
    const auto previous = m_Animation.find(animationName);
    if (previous != m_Animation.end())
    {
        m_AclClips.clear();
        ReleaseModelScene(previous->second);
        m_Animation.erase(previous);
        m_NodeAnimChannelCache.clear();
    }
    InvalidateVmdRuntimeCache();

    const VmdAnimation& loaded = m_VmdAnimations[animationName];
    Debug::Log("VMD bone-name bindings: %zu/%zu, morph bindings: %zu/%zu (%s)\n", matchedTrackCount,
               loaded.BoneTracks.size(), matchedMorphTrackCount, loaded.MorphTracks.size(), fileName);
    if (!m_IsPmxModel && (!loaded.IkTracks.empty() || !loaded.MorphTracks.empty()))
    {
        Debug::Log(
            "VMD humanoid playback supports leg/toe IK; PMX-specific append constraints and morphs require separate conversion.\n");
    }
    bool hasHumanoidIkTargets = false;
    if (!m_IsPmxModel)
    {
        for (unsigned side = 0; side < 2; ++side)
        {
            hasHumanoidIkTargets |= VmdIkBinding::Find(loaded.BoneTracks, VmdIkBinding::FootNames(side)) ||
                                    VmdIkBinding::Find(loaded.BoneTracks, VmdIkBinding::ToeNames(side));
        }
    }
    if (!loaded.BoneTracks.empty() && matchedTrackCount == 0 && !hasHumanoidIkTargets)
    {
        Debug::Log("WARNING: VMD loaded but no bone names matched this model: %s\n", fileName);
    }
    if (!loaded.MorphTracks.empty() && matchedMorphTrackCount == 0)
    {
        Debug::Log("WARNING: VMD loaded but no morph names matched this model: %s\n", fileName);
    }
    return true;
}

bool AnimationModelResource::TryLoadEmbeddedTextureByIndex(const aiString& texPath, const char* modelName,
                                                           int& outTexIndex) const
{
    if (texPath.length == 0 || texPath.data[0] != '*')
    {
        return false;
    }

    const int texIdx = atoi(&texPath.data[1]);
    if (texIdx < 0 || texIdx >= static_cast<int>(m_AiScene->mNumTextures))
    {
        return false;
    }

    aiTexture* aiTex = m_AiScene->mTextures[texIdx];
    string uniqueName = string(modelName) + "_" + texPath.C_Str();
    outTexIndex = TextureManager::LoadTextureFromMemory(uniqueName.c_str(),
                                                        reinterpret_cast<const uint8_t*>(aiTex->pcData), aiTex->mWidth);
    return true;
}

bool AnimationModelResource::TryLoadEmbeddedTextureByName(const aiString& texPath, const char* modelName,
                                                          int& outTexIndex) const
{
    for (unsigned int i = 0; i < m_AiScene->mNumTextures; ++i)
    {
        if (strcmp(m_AiScene->mTextures[i]->mFilename.C_Str(), texPath.C_Str()) != 0)
        {
            continue;
        }

        aiTexture* aiTex = m_AiScene->mTextures[i];
        string uniqueName = string(modelName) + "_" + texPath.C_Str();
        outTexIndex = TextureManager::LoadTextureFromMemory(
            uniqueName.c_str(), reinterpret_cast<const uint8_t*>(aiTex->pcData), aiTex->mWidth);
        return true;
    }
    return false;
}

int AnimationModelResource::ResolveMeshTextureIndex(const aiMesh* mesh, const char* fileName,
                                                    const string& dirPath) const
{
    int textureIndex = TextureManager::GetDefaultTextureIndex();
    if (mesh->mMaterialIndex >= m_AiScene->mNumMaterials)
    {
        return textureIndex;
    }

    aiMaterial* material = m_AiScene->mMaterials[mesh->mMaterialIndex];
    aiString texPath;
    const bool hasTexture = (material->GetTexture(aiTextureType_DIFFUSE, 0, &texPath) == AI_SUCCESS) ||
                            (material->GetTexture(aiTextureType_BASE_COLOR, 0, &texPath) == AI_SUCCESS);
    if (!hasTexture)
    {
        return textureIndex;
    }

    if (TryLoadEmbeddedTextureByIndex(texPath, fileName, textureIndex) ||
        TryLoadEmbeddedTextureByName(texPath, fileName, textureIndex))
    {
        return textureIndex;
    }

    auto toLower = [](string value) {
        return MaterialPartToLowerString(value);
    };
    auto isSupportedTextureExtension = [&](const filesystem::path& path) {
        const string ext = toLower(path.extension().string());
        return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga" || ext == ".tif" ||
               ext == ".tiff" || ext == ".dds" || ext == ".sph" || ext == ".spa";
    };
    auto pushCandidate = [](vector<filesystem::path>& paths, const filesystem::path& path) {
        if (find(paths.begin(), paths.end(), path) == paths.end())
        {
            paths.push_back(path);
        }
    };

    filesystem::path texFilePath = ModelPathFromUtf8(texPath.C_Str());
    vector<filesystem::path> candidates;
    if (texFilePath.extension() != ".tga" && texFilePath.extension() != ".TGA")
    {
        filesystem::path tgaPath = texFilePath;
        tgaPath.replace_extension(".tga");
        pushCandidate(candidates, ModelPathFromUtf8(dirPath.c_str()) / tgaPath);
        pushCandidate(candidates, ModelPathFromUtf8(dirPath.c_str()) / tgaPath.filename());
    }
    if (isSupportedTextureExtension(texFilePath))
    {
        if (texFilePath.is_absolute())
        {
            pushCandidate(candidates, texFilePath);
        }
        pushCandidate(candidates, ModelPathFromUtf8(dirPath.c_str()) / texFilePath);
        pushCandidate(candidates, ModelPathFromUtf8(dirPath.c_str()) / texFilePath.filename());
    }

    for (const auto& candidate : candidates)
    {
        if (filesystem::exists(candidate))
        {
            return TextureManager::LoadTexture(candidate);
        }
    }

    Debug::Log("WARNING: Animation model texture not found: %s\n", texPath.C_Str());
    return textureIndex;
}

bool AnimationModelResource::ApplyMeshShadingOverridePartIds(const vector<int>& overridePartIds)
{
    bool success = true;
    for (UINT meshIndex = 0; meshIndex < (UINT)m_Meshes.size(); ++meshIndex)
    {
        MeshData& meshData = m_Meshes[meshIndex];
        float targetPartId;
        if ((meshIndex < overridePartIds.size() && overridePartIds[meshIndex] >= 0))
        {
            targetPartId = static_cast<float>(overridePartIds[meshIndex]);
        }
        else
        {
            targetPartId = meshData.MaterialPartId;
        }

        for (GpuSkinVertex& vertex : m_GpuSkinVertices[meshIndex])
        {
            vertex.Diffuse.w = targetPartId;
        }
        if (meshIndex < m_BaseGpuSkinVertices.size())
        {
            for (GpuSkinVertex& vertex : m_BaseGpuSkinVertices[meshIndex])
            {
                vertex.Diffuse.w = targetPartId;
            }
        }
        if (meshData.InputVertexBuffer && !m_GpuSkinVertices[meshIndex].empty())
        {
            UINT8* pDest = nullptr;
            CD3DX12_RANGE readRange(0, 0);
            HRESULT hr = meshData.InputVertexBuffer->Map(0, &readRange, reinterpret_cast<void**>(&pDest));
            if (SUCCEEDED(hr) && pDest)
            {
                memcpy(pDest, m_GpuSkinVertices[meshIndex].data(),
                       sizeof(GpuSkinVertex) * m_GpuSkinVertices[meshIndex].size());
                meshData.InputVertexBuffer->Unmap(0, nullptr);
            }
            else
            {
                Debug::Log("ERROR: Failed to update animated mesh shading input buffer\n");
                success = false;
            }
        }

        for (int mode = 0; mode < kToonOutlineModeCount; ++mode)
        {
            auto& teoVertices = m_TeoGpuSkinVerticesByMode[meshIndex][mode];
            for (GpuSkinVertex& vertex : teoVertices)
            {
                vertex.Diffuse.w = targetPartId;
            }
            if (meshData.TeoInputVertexBuffers[mode] && !teoVertices.empty())
            {
                UINT8* pDest = nullptr;
                CD3DX12_RANGE readRange(0, 0);
                HRESULT hr = meshData.TeoInputVertexBuffers[mode]->Map(0, &readRange, reinterpret_cast<void**>(&pDest));
                if (SUCCEEDED(hr) && pDest)
                {
                    memcpy(pDest, teoVertices.data(), sizeof(GpuSkinVertex) * teoVertices.size());
                    meshData.TeoInputVertexBuffers[mode]->Unmap(0, nullptr);
                }
                else
                {
                    Debug::Log("ERROR: Failed to update animated mesh shading TEO input buffer\n");
                    success = false;
                }
            }
            if (mode == static_cast<int>(ToonOutlineMeshMode::Balanced))
            {
                m_TeoGpuSkinVertices[meshIndex] = teoVertices;
            }
        }
    }

    ++m_SkinningVersion;
    return success;
}

void AnimationModelResource::Uninit()
{
    for (UINT frame = 0; frame < RendererState::g_kFRAME_COUNT; ++frame)
    {
        if (m_BoneBuffers[frame] && m_pBoneBufferMapped[frame])
        {
            m_BoneBuffers[frame]->Unmap(0, nullptr);
            m_pBoneBufferMapped[frame] = nullptr;
        }
    }

    m_SourceModelPath.clear();
    m_MorphSourceMeshes.clear();
    m_ImportedMorphs.clear();
    m_HasImportedVmdMorphs = false;
    m_AnimationSourcePaths.clear();
    m_LookAtPose.Nodes.clear();
    m_LookAtRig = {};
    m_LookAtRigReady = m_HasLookAtPose = m_HasLookAtForward = false;
    m_ResourceMap.Clear();
    m_VmdRetargetTransforms.clear();
    m_VmdKneeFollowers = {};
    m_IsPmxModel = false;
    m_VmdTranslationScale = 1.0f;
    m_Meshes.clear();
    m_DeformVertex.clear();
    m_GpuSkinVertices.clear();
    m_BaseGpuSkinVertices.clear();
    m_Bone.clear();
    m_BoneNames.clear();
    m_BoneIndexMap.clear();
    m_AdditionalSkinningOffsets.clear();
    m_NodeAnimChannelCache.clear();
    m_AclClips.clear();
    m_AclPoseScratch1.clear();
    m_AclPoseScratch2.clear();
    m_SkinningMatrixCount = 0;
    m_BoneParentMap.clear();
    m_PmxAppendConstraints.clear();
    m_PmxIkConstraints.clear();
    m_PmxBaseVertices.clear();
    m_PmxBaseNormals.clear();
    m_PmxBaseTexCoords.clear();
    m_PmxMorphs.clear();
    m_PmxMorphIndexMap.clear();
    m_PmxRigidBodies.clear();
    m_PmxJoints.clear();
    m_PmxVertexToMeshVertices.clear();
    m_BoneMatricesScratch.clear();
    m_SkinningVersion = 0;
    m_DispatchedSkinningVersion = UINT64_MAX;
    m_LastBaseSkinningFrame = UINT64_MAX;
    m_SkinningHistorySettled = true;
    m_DispatchedOutlineSkinningVersions.fill(UINT64_MAX);
    m_LastPoseAnimation1.clear();
    m_LastPoseAnimation2.clear();
    m_LastPoseFrame1 = 0.0f;
    m_LastPoseFrame2 = 0.0f;
    m_LastPoseBlendRate = 0.0f;
    m_HasCachedPose = false;
    InvalidateVmdRuntimeCache();
    InvalidatePmxRuntimeCache();
    m_HasAppliedVmdMorphs = false;
    m_AabbCenter = {};
    m_AabbExtents = {};

    if (m_AiScene)
    {
        if (m_OwnsGeneratedAiScene)
        {
            DestroyPmxGeneratedScene(const_cast<aiScene*>(m_AiScene));
        }
        else
        {
            ReleaseModelScene(m_AiScene);
        }
        m_AiScene = nullptr;
        m_OwnsGeneratedAiScene = false;
    }
    for (auto& pair : m_Animation)
    {
        ReleaseModelScene(pair.second);
    }
    m_Animation.clear();
    m_VmdAclClips.clear();
    m_VmdAnimations.clear();
    ++m_VmdAnimationsVersion;
}

