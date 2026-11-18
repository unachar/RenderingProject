#include "pch.h"
#include "vmdanimationimpoter.h"
#include "modelimportutils.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

string DecodeAsciiFixedString(const char* data, size_t length)
{
    size_t byteCount = 0;
    while (byteCount < length && data[byteCount] != '\0')
    {
        ++byteCount;
    }
    return string(data, byteCount);
}

string DecodeShiftJisFixedString(const char* data, size_t length)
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

template <typename T> bool ReadBinary(ifstream& stream, T& value)
{
    return static_cast<bool>(stream.read(reinterpret_cast<char*>(&value), sizeof(T)));
}

template <size_t N> bool ReadBinaryArray(ifstream& stream, array<char, N>& value)
{
    return static_cast<bool>(stream.read(value.data(), static_cast<streamsize>(value.size())));
}

uint64_t GetRemainingBytes(ifstream& stream)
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

bool ReadOptionalSectionCount(ifstream& stream, uint32_t& count, const char* sectionName, const char* fileName)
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

bool SkipBinaryBytes(ifstream& stream, uint64_t byteCount, const char* sectionName, const char* fileName)
{
    if (GetRemainingBytes(stream) < byteCount)
    {
        Debug::Log("ERROR: VMD %s data is truncated: %s\n", sectionName, fileName);
        return false;
    }

    stream.seekg(static_cast<streamoff>(byteCount), ios::cur);
    return static_cast<bool>(stream);
}

float NormalizeVmdInterpolationByte(unsigned char value)
{
    return clamp(static_cast<float>(value) / 127.0f, 0.0f, 1.0f);
}

float GetYFromXOnBezier(float x, const XMFLOAT2& p1, const XMFLOAT2& p2, uint8_t iterationCount)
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
        const float df = 3.0f * k0 * t * t + 2.0f * k1 * t + k2;
        if (fabsf(df) <= 0.00001f)
        {
            break;
        }
        t = clamp(t - ft / df, 0.0f, 1.0f);
    }

    const float r = 1.0f - t;
    return t * t * t + 3.0f * t * t * r * p2.y + 3.0f * t * r * r * p1.y;
}

aiVector3D ConvertVmdPositionToAssimpLeftHanded(const aiVector3D& position)
{
    return aiVector3D(position.x, position.y, position.z);
}

aiQuaternion ConvertVmdRotationToAssimpLeftHanded(aiQuaternion rotation)
{
    rotation.Normalize();
    return rotation;
}

template <typename Key, typename Less> void SortUniqueTrack(vector<Key>& keys, Less less)
{
    sort(keys.begin(), keys.end(), less);

    vector<Key> uniqueKeys;
    uniqueKeys.reserve(keys.size());
    for (const Key& key : keys)
    {
        if (!uniqueKeys.empty() && uniqueKeys.back().Frame == key.Frame)
        {
            uniqueKeys.back() = key;
        }
        else
        {
            uniqueKeys.push_back(key);
        }
    }
    keys.swap(uniqueKeys);
}

template <typename Key>
size_t FindLowerBoundIndex(const vector<Key>& keys, float currentFrame, VmdTrackSampleCursor* cursor)
{
    if (!cursor || cursor->Track != keys.data() || currentFrame < cursor->LastFrame || cursor->NextIndex > keys.size())
    {
        const auto it = lower_bound(keys.begin(), keys.end(), currentFrame, [](const Key& key, float frame) {
            return static_cast<float>(key.Frame) < frame;
        });
        const size_t index = static_cast<size_t>(it - keys.begin());
        if (cursor)
        {
            cursor->Track = keys.data();
            cursor->NextIndex = index;
            cursor->LastFrame = currentFrame;
        }
        return index;
    }

    size_t index = cursor->NextIndex;
    while (index < keys.size() && static_cast<float>(keys[index].Frame) < currentFrame)
    {
        ++index;
    }

    cursor->NextIndex = index;
    cursor->LastFrame = currentFrame;
    return index;
}

template <typename Key>
size_t FindUpperBoundIndex(const vector<Key>& keys, float currentFrame, VmdTrackSampleCursor* cursor)
{
    if (!cursor || cursor->Track != keys.data() || currentFrame < cursor->LastFrame || cursor->NextIndex > keys.size())
    {
        const auto it = upper_bound(keys.begin(), keys.end(), currentFrame, [](float frame, const Key& key) {
            return frame < static_cast<float>(key.Frame);
        });
        const size_t index = static_cast<size_t>(it - keys.begin());
        if (cursor)
        {
            cursor->Track = keys.data();
            cursor->NextIndex = index;
            cursor->LastFrame = currentFrame;
        }
        return index;
    }

    size_t index = cursor->NextIndex;
    while (index < keys.size() && static_cast<float>(keys[index].Frame) <= currentFrame)
    {
        ++index;
    }

    cursor->NextIndex = index;
    cursor->LastFrame = currentFrame;
    return index;
}

bool LoadVmdAnimationFile(const char* fileName, VmdAnimation& outAnimation)
{
    const filesystem::path animPath = ModelPathFromUtf8(fileName);
    ifstream stream(animPath, ios::binary);
    if (!stream)
    {
        Debug::Log("ERROR: Failed to open VMD animation: %s\n", fileName);
        return false;
    }

    array<char, 30> header{};
    array<char, 20> modelName{};
    if (!ReadBinaryArray(stream, header) || !ReadBinaryArray(stream, modelName))
    {
        Debug::Log("ERROR: VMD header is too short: %s\n", fileName);
        return false;
    }

    const string headerText = DecodeAsciiFixedString(header.data(), header.size());
    if (headerText.rfind("Vocaloid Motion Data", 0) != 0)
    {
        Debug::Log("ERROR: Invalid VMD header: %s (header='%s')\n", fileName, headerText.c_str());
        return false;
    }

    VmdAnimation animation{};
    animation.ModelName = DecodeShiftJisFixedString(modelName.data(), modelName.size());
    if (!ReadBinary(stream, animation.MotionCount))
    {
        Debug::Log("ERROR: VMD motion count is missing: %s\n", fileName);
        return false;
    }

    for (uint32_t i = 0; i < animation.MotionCount; ++i)
    {
        array<char, 15> boneNameBytes{};
        uint32_t frame = 0;
        float px = 0.0f;
        float py = 0.0f;
        float pz = 0.0f;
        float qx = 0.0f;
        float qy = 0.0f;
        float qz = 0.0f;
        float qw = 1.0f;
        array<char, 64> interpolation{};

        if (!ReadBinaryArray(stream, boneNameBytes) || !ReadBinary(stream, frame) || !ReadBinary(stream, px) ||
            !ReadBinary(stream, py) || !ReadBinary(stream, pz) || !ReadBinary(stream, qx) || !ReadBinary(stream, qy) ||
            !ReadBinary(stream, qz) || !ReadBinary(stream, qw) || !ReadBinaryArray(stream, interpolation))
        {
            Debug::Log("ERROR: VMD motion data is truncated: %s (motion=%u/%u)\n", fileName, i, animation.MotionCount);
            return false;
        }

        const string boneName = DecodeShiftJisFixedString(boneNameBytes.data(), boneNameBytes.size());
        if (boneName.empty())
        {
            continue;
        }

        VmdKeyframe keyframe{};
        keyframe.Frame = frame;
        keyframe.Position = ConvertVmdPositionToAssimpLeftHanded(aiVector3D(px, py, pz));
        keyframe.Rotation = ConvertVmdRotationToAssimpLeftHanded(aiQuaternion(qw, qx, qy, qz));
        keyframe.XP1 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[0])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[4])));
        keyframe.XP2 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[8])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[12])));
        keyframe.YP1 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[1])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[5])));
        keyframe.YP2 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[9])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[13])));
        keyframe.ZP1 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[2])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[6])));
        keyframe.ZP2 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[10])),
                                NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[14])));
        keyframe.RotP1 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[3])),
                                  NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[7])));
        keyframe.RotP2 = XMFLOAT2(NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[11])),
                                  NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[15])));
        animation.BoneTracks[boneName].push_back(keyframe);
        animation.MaxFrame = max(animation.MaxFrame, frame);
    }

    if (!ReadOptionalSectionCount(stream, animation.MorphCount, "morph", fileName))
    {
        return false;
    }
    for (uint32_t i = 0; i < animation.MorphCount; ++i)
    {
        array<char, 15> morphNameBytes{};
        uint32_t frame = 0;
        float weight = 0.0f;
        if (!ReadBinaryArray(stream, morphNameBytes) || !ReadBinary(stream, frame) || !ReadBinary(stream, weight))
        {
            Debug::Log("ERROR: VMD morph data is truncated: %s (morph=%u/%u)\n", fileName, i, animation.MorphCount);
            return false;
        }

        const string morphName = DecodeShiftJisFixedString(morphNameBytes.data(), morphNameBytes.size());
        if (!morphName.empty())
        {
            animation.MorphTracks[morphName].push_back({frame, weight});
            animation.MaxFrame = max(animation.MaxFrame, frame);
        }
    }

    if (!ReadOptionalSectionCount(stream, animation.CameraCount, "camera", fileName))
    {
        return false;
    }
    if (GetRemainingBytes(stream) < static_cast<uint64_t>(animation.CameraCount) * 61u)
    {
        Debug::Log("ERROR: VMD camera data is truncated: %s\n", fileName);
        return false;
    }
    animation.CameraTrack.reserve(animation.CameraCount);
    for (uint32_t i = 0; i < animation.CameraCount; ++i)
    {
        VmdCameraKeyframe key;
        array<char, 24> interpolation{};
        uint32_t viewAngle = 30;
        uint8_t orthographic = 0;
        if (!ReadBinary(stream, key.Frame) || !ReadBinary(stream, key.Distance) ||
            !ReadBinary(stream, key.Center.x) || !ReadBinary(stream, key.Center.y) ||
            !ReadBinary(stream, key.Center.z) || !ReadBinary(stream, key.Rotation.x) ||
            !ReadBinary(stream, key.Rotation.y) || !ReadBinary(stream, key.Rotation.z) ||
            !ReadBinaryArray(stream, interpolation) || !ReadBinary(stream, viewAngle) ||
            !ReadBinary(stream, orthographic))
        {
            return false;
        }
        if (!isfinite(key.Distance) || !isfinite(key.Center.x) || !isfinite(key.Center.y) ||
            !isfinite(key.Center.z) || !isfinite(key.Rotation.x) || !isfinite(key.Rotation.y) ||
            !isfinite(key.Rotation.z))
        {
            Debug::Log("ERROR: VMD camera contains non-finite values: %s\n", fileName);
            return false;
        }
        for (size_t channel = 0; channel < key.P1.size(); ++channel)
        {
            const size_t offset = channel * 4;
            key.P1[channel] = {NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[offset])),
                               NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[offset + 2]))};
            key.P2[channel] = {NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[offset + 1])),
                               NormalizeVmdInterpolationByte(static_cast<unsigned char>(interpolation[offset + 3]))};
        }
        key.Fov = XMConvertToRadians(static_cast<float>(clamp(viewAngle, 1u, 179u)));
        key.Perspective = orthographic == 0;
        animation.CameraTrack.push_back(key);
        animation.MaxFrame = max(animation.MaxFrame, key.Frame);
    }
    SortUniqueTrack(animation.CameraTrack, [](const VmdCameraKeyframe& a, const VmdCameraKeyframe& b) {
        return a.Frame < b.Frame;
    });

    if (!ReadOptionalSectionCount(stream, animation.LightCount, "light", fileName) ||
        !SkipBinaryBytes(stream, static_cast<uint64_t>(animation.LightCount) * 28u, "light", fileName))
    {
        return false;
    }

    if (!ReadOptionalSectionCount(stream, animation.ShadowCount, "shadow", fileName) ||
        !SkipBinaryBytes(stream, static_cast<uint64_t>(animation.ShadowCount) * 9u, "shadow", fileName))
    {
        return false;
    }

    if (!ReadOptionalSectionCount(stream, animation.IkCount, "IK", fileName))
    {
        return false;
    }
    for (uint32_t i = 0; i < animation.IkCount; ++i)
    {
        uint32_t frame = 0;
        unsigned char show = 0;
        uint32_t ikInfoCount = 0;
        if (!ReadBinary(stream, frame) || !ReadBinary(stream, show) || !ReadBinary(stream, ikInfoCount))
        {
            Debug::Log("ERROR: VMD IK data is truncated: %s (ik=%u/%u)\n", fileName, i, animation.IkCount);
            return false;
        }

        for (uint32_t info = 0; info < ikInfoCount; ++info)
        {
            array<char, 20> ikNameBytes{};
            unsigned char enable = 0;
            if (!ReadBinaryArray(stream, ikNameBytes) || !ReadBinary(stream, enable))
            {
                Debug::Log("ERROR: VMD IK info is truncated: %s (ik=%u/%u, info=%u/%u)\n", fileName, i,
                           animation.IkCount, info, ikInfoCount);
                return false;
            }

            const string ikName = DecodeShiftJisFixedString(ikNameBytes.data(), ikNameBytes.size());
            if (!ikName.empty())
            {
                animation.IkTracks[ikName].push_back({frame, enable != 0});
                animation.MaxFrame = max(animation.MaxFrame, frame);
            }
        }
    }

    for (auto& pair : animation.BoneTracks)
    {
        SortUniqueTrack(pair.second, [](const VmdKeyframe& a, const VmdKeyframe& b) {
            return a.Frame < b.Frame;
        });
    }

    for (auto& pair : animation.MorphTracks)
    {
        SortUniqueTrack(pair.second, [](const VmdScalarKeyframe& a, const VmdScalarKeyframe& b) {
            return a.Frame < b.Frame;
        });
    }

    for (auto& pair : animation.IkTracks)
    {
        SortUniqueTrack(pair.second, [](const VmdIkKeyframe& a, const VmdIkKeyframe& b) {
            return a.Frame < b.Frame;
        });
    }

    outAnimation = move(animation);
    return true;
}

VmdCameraSample SampleVmdCameraTrack(const vector<VmdCameraKeyframe>& keys, float currentFrame)
{
    if (keys.empty())
    {
        return {};
    }
    const size_t nextIndex = FindUpperBoundIndex(keys, currentFrame, nullptr);
    if (nextIndex == 0)
    {
        return keys.front();
    }
    if (nextIndex == keys.size())
    {
        return keys.back();
    }
    const auto& previous = keys[nextIndex - 1];
    const auto& next = keys[nextIndex];
    // Adjacent frames represent a camera cut, not a fast interpolated move.
    if (next.Frame - previous.Frame == 1)
    {
        return previous;
    }
    const float fraction = clamp((currentFrame - static_cast<float>(previous.Frame)) /
                                     static_cast<float>(next.Frame - previous.Frame), 0.0f, 1.0f);
    array<float, 6> weights{};
    for (size_t channel = 0; channel < weights.size(); ++channel)
    {
        weights[channel] = GetYFromXOnBezier(fraction, next.P1[channel], next.P2[channel], 8);
    }
    const auto interpolate = [](float a, float b, float weight) {
        return a + (b - a) * weight;
    };
    VmdCameraSample sample;
    sample.Center = {interpolate(previous.Center.x, next.Center.x, weights[0]),
                     interpolate(previous.Center.y, next.Center.y, weights[1]),
                     interpolate(previous.Center.z, next.Center.z, weights[2])};
    sample.Rotation = {interpolate(previous.Rotation.x, next.Rotation.x, weights[3]),
                       interpolate(previous.Rotation.y, next.Rotation.y, weights[3]),
                       interpolate(previous.Rotation.z, next.Rotation.z, weights[3])};
    sample.Distance = interpolate(previous.Distance, next.Distance, weights[4]);
    sample.Fov = interpolate(previous.Fov, next.Fov, weights[5]);
    sample.Perspective = previous.Perspective;
    return sample;
}

float VmdToFrameTime(const VmdAnimation* animation, float timeSeconds)
{
    float currentFrame = max(0.0f, timeSeconds) * 30.0f;
    if (animation && animation->MaxFrame > 0)
    {
        currentFrame = fmod(currentFrame, static_cast<float>(animation->MaxFrame) + 1.0f);
    }
    return currentFrame;
}

void ResetVmdSampleCursor(VmdTrackSampleCursor& cursor)
{
    cursor.Track = nullptr;
    cursor.NextIndex = 0;
    cursor.LastFrame = -1.0f;
}

void SampleVmdBoneTrack(const vector<VmdKeyframe>* keys, float currentFrame, aiQuaternion& outRotation,
                        aiVector3D& outPosition)
{
    VmdTrackSampleCursor cursor{};
    SampleVmdBoneTrackCached(keys, currentFrame, cursor, outRotation, outPosition);
}

namespace
{
    struct CompressedTrackRef
    {
        VmdCompressedTrackSource* Source = nullptr;
        uint32_t Track = 0;
    };
    unordered_map<const void*, CompressedTrackRef> g_CompressedTracks;
    uint64_t g_CompressedGeneration = 1; // 登録 / 解除のたびに進める（カーソルの解決結果を無効にする）

    // keys が圧縮トラックなら、カーソルに解決結果を入れて true を返す。何も登録されていなければ即 false（通常の経路）
    bool ResolveCompressedTrack(const void* keys, VmdTrackSampleCursor& cursor)
    {
        if (g_CompressedTracks.empty() || !keys)
        {
            return false;
        }
        if (cursor.CompressedKeys != keys || cursor.CompressedGeneration != g_CompressedGeneration)
        {
            cursor.CompressedKeys = keys;
            cursor.CompressedGeneration = g_CompressedGeneration;
            const auto found = g_CompressedTracks.find(keys);
            if (found == g_CompressedTracks.end())
            {
                cursor.CompressedSource = nullptr;
            }
            else
            {
                cursor.CompressedSource = found->second.Source;
                cursor.CompressedTrack = found->second.Track;
            }
        }
        return cursor.CompressedSource != nullptr;
    }

    void SampleBoneTrackLegacy(const vector<VmdKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor,
                               aiQuaternion& outRotation, aiVector3D& outPosition);
    float SampleMorphTrackLegacy(const vector<VmdScalarKeyframe>* keys, float currentFrame,
                                 VmdTrackSampleCursor& cursor);
}

void RegisterVmdCompressedBoneTrack(const vector<VmdKeyframe>* keys, VmdCompressedTrackSource* source, uint32_t track)
{
    if (keys && source)
    {
        g_CompressedTracks[keys] = {source, track};
        ++g_CompressedGeneration;
    }
}

void RegisterVmdCompressedMorphTrack(const vector<VmdScalarKeyframe>* keys, VmdCompressedTrackSource* source,
                                     uint32_t track)
{
    if (keys && source)
    {
        g_CompressedTracks[keys] = {source, track};
        ++g_CompressedGeneration;
    }
}

void UnregisterVmdCompressedTrack(const void* keys)
{
    if (g_CompressedTracks.erase(keys) != 0)
    {
        ++g_CompressedGeneration;
    }
}

void SampleVmdBoneTrackRaw(const vector<VmdKeyframe>* keys, float currentFrame, aiQuaternion& outRotation,
                           aiVector3D& outPosition)
{
    VmdTrackSampleCursor cursor{};
    SampleBoneTrackLegacy(keys, currentFrame, cursor, outRotation, outPosition);
}

float SampleVmdMorphTrackRaw(const vector<VmdScalarKeyframe>* keys, float currentFrame)
{
    VmdTrackSampleCursor cursor{};
    return SampleMorphTrackLegacy(keys, currentFrame, cursor);
}

void SampleVmdBoneTrackCached(const vector<VmdKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor,
                              aiQuaternion& outRotation, aiVector3D& outPosition)
{
    if (ResolveCompressedTrack(keys, cursor) &&
        cursor.CompressedSource->SampleBoneTrack(cursor.CompressedTrack, currentFrame, outRotation, outPosition))
    {
        return;
    }
    SampleBoneTrackLegacy(keys, currentFrame, cursor, outRotation, outPosition);
}

float SampleVmdMorphTrackCached(const vector<VmdScalarKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor)
{
    float value = 0.0f;
    if (ResolveCompressedTrack(keys, cursor) &&
        cursor.CompressedSource->SampleMorphTrack(cursor.CompressedTrack, currentFrame, value))
    {
        return value;
    }
    return SampleMorphTrackLegacy(keys, currentFrame, cursor);
}

namespace
{
void SampleBoneTrackLegacy(const vector<VmdKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor,
                           aiQuaternion& outRotation, aiVector3D& outPosition)
{
    outRotation = aiQuaternion(1.0f, 0.0f, 0.0f, 0.0f);
    outPosition = aiVector3D(0.0f, 0.0f, 0.0f);

    if (!keys || keys->empty())
    {
        return;
    }

    const size_t nextIndex = FindLowerBoundIndex(*keys, currentFrame, &cursor);
    auto nextIt = keys->begin() + static_cast<ptrdiff_t>(nextIndex);

    if (nextIt == keys->begin())
    {
        outRotation = nextIt->Rotation;
        outPosition = nextIt->Position;
        return;
    }

    if (nextIt == keys->end())
    {
        outRotation = keys->back().Rotation;
        outPosition = keys->back().Position;
        return;
    }

    const VmdKeyframe& next = *nextIt;
    const VmdKeyframe& prev = *(nextIt - 1);
    if (next.Frame == prev.Frame)
    {
        outRotation = next.Rotation;
        outPosition = next.Position;
        return;
    }

    const float linearFactor = clamp(
        (currentFrame - static_cast<float>(prev.Frame)) / static_cast<float>(next.Frame - prev.Frame), 0.0f, 1.0f);
    const float xFactor = GetYFromXOnBezier(linearFactor, next.XP1, next.XP2, 5);
    const float yFactor = GetYFromXOnBezier(linearFactor, next.YP1, next.YP2, 5);
    const float zFactor = GetYFromXOnBezier(linearFactor, next.ZP1, next.ZP2, 5);
    const float rotFactor = GetYFromXOnBezier(linearFactor, next.RotP1, next.RotP2, 5);
    outPosition.x = prev.Position.x * (1.0f - xFactor) + next.Position.x * xFactor;
    outPosition.y = prev.Position.y * (1.0f - yFactor) + next.Position.y * yFactor;
    outPosition.z = prev.Position.z * (1.0f - zFactor) + next.Position.z * zFactor;
    aiQuaternion::Interpolate(outRotation, prev.Rotation, next.Rotation, rotFactor);
    outRotation.Normalize();
}

} // namespace

float SampleVmdMorphTrack(const vector<VmdScalarKeyframe>* keys, float currentFrame)
{
    VmdTrackSampleCursor cursor{};
    return SampleVmdMorphTrackCached(keys, currentFrame, cursor);
}

namespace
{
float SampleMorphTrackLegacy(const vector<VmdScalarKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor)
{
    if (!keys || keys->empty())
    {
        return 0.0f;
    }

    const size_t nextIndex = FindLowerBoundIndex(*keys, currentFrame, &cursor);
    auto nextIt = keys->begin() + static_cast<ptrdiff_t>(nextIndex);
    if (nextIt == keys->begin())
    {
        return nextIt->Value;
    }
    if (nextIt == keys->end())
    {
        return keys->back().Value;
    }

    const VmdScalarKeyframe& next = *nextIt;
    const VmdScalarKeyframe& prev = *(nextIt - 1);
    if (next.Frame == prev.Frame)
    {
        return next.Value;
    }

    const float factor = clamp(
        (currentFrame - static_cast<float>(prev.Frame)) / static_cast<float>(next.Frame - prev.Frame), 0.0f, 1.0f);
    return prev.Value * (1.0f - factor) + next.Value * factor;
}
} // namespace

bool SampleVmdIkTrack(const vector<VmdIkKeyframe>* keys, float currentFrame)
{
    VmdTrackSampleCursor cursor{};
    return SampleVmdIkTrackCached(keys, currentFrame, cursor);
}

bool SampleVmdIkTrackCached(const vector<VmdIkKeyframe>* keys, float currentFrame, VmdTrackSampleCursor& cursor)
{
    if (!keys || keys->empty())
    {
        return true;
    }

    const size_t nextIndex = FindUpperBoundIndex(*keys, currentFrame, &cursor);
    auto nextIt = keys->begin() + static_cast<ptrdiff_t>(nextIndex);
    if (nextIt == keys->begin())
    {
        return keys->front().Enable;
    }
    return (nextIt - 1)->Enable;
}
