#pragma once

#include "main.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "scene.h"

struct VmdKeyframe
{
    uint32_t Frame = 0;
    aiVector3D Position{};
    aiQuaternion Rotation{};
    XMFLOAT2 XP1{0, 0}, XP2{1, 1};
    XMFLOAT2 YP1{0, 0}, YP2{1, 1};
    XMFLOAT2 ZP1{0, 0}, ZP2{1, 1};
    XMFLOAT2 RotP1{0, 0}, RotP2{1, 1};
};

struct VmdScalarKeyframe
{
    uint32_t Frame = 0;
    float Value = 0.0f;
};

struct VmdIkKeyframe
{
    uint32_t Frame = 0;
    bool Enable = true;
};

struct VmdCameraSample
{
    XMFLOAT3 Center{};
    XMFLOAT3 Rotation{};
    float Distance = -45.0f;
    float Fov = DirectX::XM_PI / 6.0f;
    bool Perspective = true;
};

struct VmdCameraKeyframe : VmdCameraSample
{
    uint32_t Frame = 0;
    // Position X/Y/Z, Euler rotation, distance, field of view.
    array<XMFLOAT2, 6> P1{};
    array<XMFLOAT2, 6> P2{{{1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}}};
};

struct VmdAnimation
{
    string ModelName{};
    uint32_t MaxFrame = 0;
    uint32_t MotionCount = 0;
    uint32_t MorphCount = 0;
    uint32_t CameraCount = 0;
    uint32_t LightCount = 0;
    uint32_t ShadowCount = 0;
    uint32_t IkCount = 0;
    unordered_map<string, vector<VmdKeyframe>> BoneTracks{};
    unordered_map<string, vector<VmdScalarKeyframe>> MorphTracks{};
    unordered_map<string, vector<VmdIkKeyframe>> IkTracks{};
    vector<VmdCameraKeyframe> CameraTrack{};
};

// ACL で圧縮したトラックの供給元（ACLCompression::AclDecompressor が実装する）。
// 登録したトラックは、SampleVmdBoneTrackCached / SampleVmdMorphTrackCached が元のキーフレームの代わりにここから読む。
class VmdCompressedTrackSource
{
  public:
    virtual ~VmdCompressedTrackSource() = default;
    virtual bool SampleBoneTrack(uint32_t track, float frame, aiQuaternion& rotation, aiVector3D& position) = 0;
    virtual bool SampleMorphTrack(uint32_t track, float frame, float& value) = 0;
};

struct VmdTrackSampleCursor
{
    const void* Track = nullptr;
    size_t NextIndex = 0;
    float LastFrame = -1.0f;
    // 圧縮トラックの解決結果（登録の世代が変わったら引き直す）
    const void* CompressedKeys = nullptr;
    VmdCompressedTrackSource* CompressedSource = nullptr;
    uint32_t CompressedTrack = 0;
    uint64_t CompressedGeneration = 0;
};

bool LoadVmdAnimationFile(const char* fileName, VmdAnimation& outAnimation);
VmdCameraSample SampleVmdCameraTrack(const vector<VmdCameraKeyframe>& keys, float currentFrame);
float VmdToFrameTime(const VmdAnimation* animation, float timeSeconds);
void ResetVmdSampleCursor(VmdTrackSampleCursor& cursor);
void SampleVmdBoneTrack(const vector<VmdKeyframe>* keys, float currentFrame, aiQuaternion& outRotation,
                        aiVector3D& outPosition);
void SampleVmdBoneTrackCached(const vector<VmdKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor,
                              aiQuaternion& outRotation, aiVector3D& outPosition);
float SampleVmdMorphTrack(const vector<VmdScalarKeyframe>* keys, float currentFrame);
float SampleVmdMorphTrackCached(const vector<VmdScalarKeyframe>* keys, float currentFrame,
                                VmdTrackSampleCursor& cursor);
// 圧縮トラックの登録 / 解除（keys はアニメーションが持つキー列の先頭の vector へのポインター）
void RegisterVmdCompressedBoneTrack(const vector<VmdKeyframe>* keys, VmdCompressedTrackSource* source, uint32_t track);
void RegisterVmdCompressedMorphTrack(const vector<VmdScalarKeyframe>* keys, VmdCompressedTrackSource* source,
                                     uint32_t track);
void UnregisterVmdCompressedTrack(const void* keys);
// 圧縮を経由せず、元のキーフレームから補間する（圧縮時の焼き込みと検証に使う）
void SampleVmdBoneTrackRaw(const vector<VmdKeyframe>* keys, float currentFrame, aiQuaternion& outRotation,
                           aiVector3D& outPosition);
float SampleVmdMorphTrackRaw(const vector<VmdScalarKeyframe>* keys, float currentFrame);
bool SampleVmdIkTrack(const vector<VmdIkKeyframe>* keys, float currentFrame);
bool SampleVmdIkTrackCached(const vector<VmdIkKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor);
