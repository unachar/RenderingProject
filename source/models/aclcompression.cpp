#include "pch.h"
#include "aclcompression.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace ACLCompression
{
    namespace
    {
        constexpr float kFramesPerSecond = 30.0f;
        constexpr uint32_t kMaxFrameLimit = 1000000;

        double RotationErrorDegrees(const float first[4], const float second[4])
        {
            double dot = 0;
            double a = 0;
            double b = 0;
            for (int i = 0; i < 4; ++i)
            {
                dot += double(first[i]) * second[i];
                a += double(first[i]) * first[i];
                b += double(second[i]) * second[i];
            }
            const double denominator = std::sqrt(a * b);
            if (denominator <= 0.0)
            {
                return 180.0;
            }
            return 2.0 * std::acos((std::min)(1.0, std::abs(dot) / denominator)) * 180.0 / 3.141592653589793;
        }

        double PositionError(const float first[3], const float second[3])
        {
            double sum = 0;
            for (int i = 0; i < 3; ++i)
            {
                const double difference = double(first[i]) - second[i];
                sum += difference * difference;
            }
            return std::sqrt(sum);
        }

        AnimationCompression::VmdBoneSample ToSample(const aiQuaternion& rotation, const aiVector3D& position)
        {
            AnimationCompression::VmdBoneSample sample;
            sample.Rotation[0] = rotation.x;
            sample.Rotation[1] = rotation.y;
            sample.Rotation[2] = rotation.z;
            sample.Rotation[3] = rotation.w;
            sample.Position[0] = position.x;
            sample.Position[1] = position.y;
            sample.Position[2] = position.z;
            return sample;
        }
    }

    // ============================================================================
    // AclCompressor
    // ============================================================================

    AclCompressor::AclCompressor()
    {
    }

    AclCompressor::~AclCompressor()
    {
    }

    bool AclCompressor::Compress(const VmdAnimation& animation, const CompressionSettings& settings,
                                 CompressedAnimation& outCompressed)
    {
        m_lastError.clear();

        // 最大フレーム：読み込み時の値に加えて、キー列の最後のフレームも見る（食い違っても取りこぼさない）
        uint32_t maxFrame = animation.MaxFrame;
        for (const auto& pair : animation.BoneTracks)
        {
            if (!pair.second.empty())
            {
                maxFrame = (std::max)(maxFrame, pair.second.back().Frame);
            }
        }
        for (const auto& pair : animation.MorphTracks)
        {
            if (!pair.second.empty())
            {
                maxFrame = (std::max)(maxFrame, pair.second.back().Frame);
            }
        }
        if (maxFrame > kMaxFrameLimit)
        {
            m_lastError = "VMD animation is too long for ACL compression";
            return false;
        }
        if (animation.BoneTracks.empty() && animation.MorphTracks.empty())
        {
            m_lastError = "VMD animation has no bone or morph tracks";
            return false;
        }

        // トラックの並びを固定する（unordered_map の順序に依存しない）
        std::vector<std::string> boneNames;
        boneNames.reserve(animation.BoneTracks.size());
        for (const auto& pair : animation.BoneTracks)
        {
            boneNames.push_back(pair.first);
        }
        std::sort(boneNames.begin(), boneNames.end());
        std::vector<std::string> morphNames;
        morphNames.reserve(animation.MorphTracks.size());
        for (const auto& pair : animation.MorphTracks)
        {
            morphNames.push_back(pair.first);
        }
        std::sort(morphNames.begin(), morphNames.end());

        const uint32_t samples = maxFrame + 1;
        size_t originalSize = 0;
        AnimationCompression::VmdClipBuildInput input;
        input.SampleCount = samples;
        // ACL の許容誤差：回転誤差を、シェル距離 1 での位置誤差に換算して、位置の許容と小さい方を使う
        const float rotationAsPosition = settings.maxRotationErrorDegrees * 3.14159265f / 180.0f;
        input.PositionPrecision = (std::min)(settings.maxTranslationError, rotationAsPosition);
        input.MorphPrecision = settings.maxMorphError * 0.1f;
        input.MaxPositionError = settings.maxTranslationError;
        input.MaxRotationErrorDegrees = settings.maxRotationErrorDegrees;
        input.MaxMorphError = settings.maxMorphError;

        // 元のキーフレームを整数フレームごとに焼く（ベジェ補間を含む。圧縮を経由しない経路で読む）
        input.Bones.reserve(boneNames.size());
        for (const auto& name : boneNames)
        {
            const auto& keys = animation.BoneTracks.at(name);
            originalSize += keys.size() * sizeof(VmdKeyframe);
            std::vector<AnimationCompression::VmdBoneSample> track(samples);
            for (uint32_t frame = 0; frame < samples; ++frame)
            {
                aiQuaternion rotation;
                aiVector3D position;
                SampleVmdBoneTrackRaw(&keys, static_cast<float>(frame), rotation, position);
                track[frame] = ToSample(rotation, position);
            }
            input.Bones.push_back(std::move(track));
        }
        input.Morphs.reserve(morphNames.size());
        for (const auto& name : morphNames)
        {
            const auto& keys = animation.MorphTracks.at(name);
            originalSize += keys.size() * sizeof(VmdScalarKeyframe);
            std::vector<float> track(samples);
            for (uint32_t frame = 0; frame < samples; ++frame)
            {
                track[frame] = SampleVmdMorphTrackRaw(&keys, static_cast<float>(frame));
            }
            input.Morphs.push_back(std::move(track));
        }

        AnimationCompression::VmdAclClip clip;
        if (!clip.Build(input))
        {
            m_lastError = clip.LastError();
            return false;
        }

        // フレームの間：焼いた整数フレームの線形補間が、元のベジェ補間から大きくずれないことを確かめる
        for (size_t track = 0; track < boneNames.size(); ++track)
        {
            const auto& keys = animation.BoneTracks.at(boneNames[track]);
            for (uint32_t frame = 0; frame + 1 < samples; ++frame)
            {
                const float middle = static_cast<float>(frame) + 0.5f;
                aiQuaternion rotation;
                aiVector3D position;
                SampleVmdBoneTrackRaw(&keys, middle, rotation, position);
                const auto expected = ToSample(rotation, position);
                float decodedRotation[4];
                float decodedPosition[3];
                if (!clip.SampleBone(static_cast<uint32_t>(track), middle, decodedRotation, decodedPosition))
                {
                    m_lastError = "Failed to decode an ACL VMD bone sample";
                    return false;
                }
                if (PositionError(decodedPosition, expected.Position) > settings.maxInterpolationTranslation ||
                    RotationErrorDegrees(decodedRotation, expected.Rotation) > settings.maxInterpolationRotationDegrees)
                {
                    m_lastError = "Between-frame interpolation of bone '" + boneNames[track] +
                                  "' differs from the VMD curve beyond the limit";
                    return false;
                }
            }
        }
        for (size_t track = 0; track < morphNames.size(); ++track)
        {
            const auto& keys = animation.MorphTracks.at(morphNames[track]);
            for (uint32_t frame = 0; frame + 1 < samples; ++frame)
            {
                const float middle = static_cast<float>(frame) + 0.5f;
                float decoded = 0.0f;
                if (!clip.SampleMorph(static_cast<uint32_t>(track), middle, decoded))
                {
                    m_lastError = "Failed to decode an ACL VMD morph sample";
                    return false;
                }
                if (std::abs(decoded - SampleVmdMorphTrackRaw(&keys, middle)) > settings.maxMorphError)
                {
                    m_lastError = "Between-frame interpolation of morph '" + morphNames[track] +
                                  "' differs from the VMD track beyond the limit";
                    return false;
                }
            }
        }

        const auto statistics = clip.GetStatistics();
        outCompressed = CompressedAnimation{};
        outCompressed.name = animation.ModelName;
        outCompressed.maxFrame = maxFrame;
        outCompressed.duration = static_cast<float>(maxFrame) / kFramesPerSecond;
        outCompressed.boneCount = static_cast<uint32_t>(boneNames.size());
        outCompressed.morphCount = static_cast<uint32_t>(morphNames.size());
        outCompressed.boneNames = std::move(boneNames);
        outCompressed.morphNames = std::move(morphNames);
        outCompressed.compressedData = clip.Serialize();
        outCompressed.originalSize = originalSize;
        outCompressed.compressedSize = outCompressed.compressedData.size();
        outCompressed.compressionRatio =
            originalSize > 0 ? static_cast<float>(outCompressed.compressedSize) / static_cast<float>(originalSize) : 0.0f;
        outCompressed.maxRotationError = static_cast<float>(statistics.MaxRotationErrorDegrees);
        outCompressed.maxTranslationError = static_cast<float>(statistics.MaxPositionError);

        m_stats.totalOriginalSize += outCompressed.originalSize;
        m_stats.totalCompressedSize += outCompressed.compressedSize;
        if (m_stats.totalOriginalSize > 0)
        {
            m_stats.averageCompressionRatio =
                static_cast<float>(m_stats.totalCompressedSize) / static_cast<float>(m_stats.totalOriginalSize);
        }
        // 誤差の平均（圧縮したアニメーションごとの最大誤差の平均）
        const float count = static_cast<float>(++m_compressedCount);
        m_stats.averageRotationError += (outCompressed.maxRotationError - m_stats.averageRotationError) / count;
        m_stats.averageTranslationError += (outCompressed.maxTranslationError - m_stats.averageTranslationError) / count;
        return true;
    }

    bool AclCompressor::CompressBatch(const std::vector<std::pair<std::string, const VmdAnimation*>>& animations,
                                     const CompressionSettings& settings,
                                     std::vector<CompressedAnimation>& outCompressed)
    {
        outCompressed.clear();
        outCompressed.reserve(animations.size());

        for (const auto& pair : animations)
        {
            if (!pair.second)
            {
                m_lastError = "Null animation pointer in batch: " + pair.first;
                return false;
            }

            CompressedAnimation compressed;
            if (!Compress(*pair.second, settings, compressed))
            {
                m_lastError = "Failed to compress animation: " + pair.first + " (" + m_lastError + ")";
                return false;
            }
            compressed.name = pair.first;
            outCompressed.push_back(std::move(compressed));
        }

        return true;
    }

    AclCompressor::Statistics AclCompressor::GetStatistics() const
    {
        return m_stats;
    }

    // ============================================================================
    // AclDecompressor
    // ============================================================================

    struct AclDecompressor::Impl
    {
        AnimationCompression::VmdAclClip clip;
        std::unordered_map<std::string, uint32_t> bones;
        std::unordered_map<std::string, uint32_t> morphs;
    };

    AclDecompressor::AclDecompressor() : m_impl(std::make_unique<Impl>())
    {
    }

    AclDecompressor::~AclDecompressor()
    {
        // 登録を残すと、同じアドレスに作られた別のキー列が、破棄済みのデコーダーを引いてしまう
        for (const void* keys : m_registeredKeys)
        {
            UnregisterVmdCompressedTrack(keys);
        }
    }

    bool AclDecompressor::Load(const CompressedAnimation& compressed)
    {
        auto impl = std::make_unique<Impl>();
        if (compressed.compressedData.empty() ||
            !impl->clip.Deserialize(compressed.compressedData.data(), compressed.compressedData.size()))
        {
            return false;
        }
        // 名前の数と、圧縮データのトラック数が合っていること
        if (impl->clip.BoneCount() != compressed.boneNames.size() ||
            impl->clip.MorphCount() != compressed.morphNames.size())
        {
            return false;
        }
        for (uint32_t index = 0; index < compressed.boneNames.size(); ++index)
        {
            impl->bones.emplace(compressed.boneNames[index], index);
        }
        for (uint32_t index = 0; index < compressed.morphNames.size(); ++index)
        {
            impl->morphs.emplace(compressed.morphNames[index], index);
        }
        m_impl = std::move(impl);

        m_boneNames = compressed.boneNames;
        m_morphNames = compressed.morphNames;
        m_maxFrame = compressed.maxFrame;
        m_duration = compressed.duration;
        m_compressedSize = compressed.compressedSize;
        m_compressionRatio = compressed.compressionRatio;
        return true;
    }

    uint32_t AclDecompressor::FindBoneTrack(const std::string& boneName) const
    {
        const auto found = m_impl->bones.find(boneName);
        return found == m_impl->bones.end() ? UINT32_MAX : found->second;
    }

    uint32_t AclDecompressor::FindMorphTrack(const std::string& morphName) const
    {
        const auto found = m_impl->morphs.find(morphName);
        return found == m_impl->morphs.end() ? UINT32_MAX : found->second;
    }

    bool AclDecompressor::SampleBoneTrack(uint32_t track, float frame, aiQuaternion& rotation, aiVector3D& position)
    {
        float decodedRotation[4];
        float decodedPosition[3];
        if (!m_impl->clip.SampleBone(track, frame, decodedRotation, decodedPosition))
        {
            return false;
        }
        rotation = aiQuaternion(decodedRotation[3], decodedRotation[0], decodedRotation[1], decodedRotation[2]);
        rotation.Normalize();
        position = aiVector3D(decodedPosition[0], decodedPosition[1], decodedPosition[2]);
        return true;
    }

    bool AclDecompressor::SampleMorphTrack(uint32_t track, float frame, float& value)
    {
        return m_impl->clip.SampleMorph(track, frame, value);
    }

    bool AclDecompressor::SampleBoneTransform(const std::string& boneName, float frame, DirectX::XMVECTOR& outRotation,
                                              DirectX::XMVECTOR& outPosition) const
    {
        const uint32_t track = FindBoneTrack(boneName);
        float rotation[4];
        float position[3];
        if (track == UINT32_MAX || !m_impl->clip.SampleBone(track, frame, rotation, position))
        {
            return false;
        }
        outRotation = DirectX::XMVectorSet(rotation[0], rotation[1], rotation[2], rotation[3]);
        outPosition = DirectX::XMVectorSet(position[0], position[1], position[2], 0.0f);
        return true;
    }

    bool AclDecompressor::SampleAllBones(float frame, std::vector<DirectX::XMVECTOR>& outRotations,
                                         std::vector<DirectX::XMVECTOR>& outPositions) const
    {
        const uint32_t count = m_impl->clip.BoneCount();
        outRotations.resize(count);
        outPositions.resize(count);
        for (uint32_t track = 0; track < count; ++track)
        {
            float rotation[4];
            float position[3];
            if (!m_impl->clip.SampleBone(track, frame, rotation, position))
            {
                return false;
            }
            outRotations[track] = DirectX::XMVectorSet(rotation[0], rotation[1], rotation[2], rotation[3]);
            outPositions[track] = DirectX::XMVectorSet(position[0], position[1], position[2], 0.0f);
        }
        return true;
    }

    float AclDecompressor::SampleMorph(const std::string& morphName, float frame) const
    {
        const uint32_t track = FindMorphTrack(morphName);
        float value = 0.0f;
        if (track == UINT32_MAX || !m_impl->clip.SampleMorph(track, frame, value))
        {
            return 0.0f;
        }
        return value;
    }

    void AclDecompressor::RegisterTracks(const VmdAnimation& animation)
    {
        for (const auto& [name, track] : m_impl->bones)
        {
            const auto found = animation.BoneTracks.find(name);
            if (found != animation.BoneTracks.end())
            {
                RegisterVmdCompressedBoneTrack(&found->second, this, track);
                m_registeredKeys.push_back(&found->second);
            }
        }
        for (const auto& [name, track] : m_impl->morphs)
        {
            const auto found = animation.MorphTracks.find(name);
            if (found != animation.MorphTracks.end())
            {
                RegisterVmdCompressedMorphTrack(&found->second, this, track);
                m_registeredKeys.push_back(&found->second);
            }
        }
    }

    // ============================================================================
    // 実行時の入口
    // ============================================================================

    bool IsEnabled()
    {
#if RENDERINGPROJECT_USE_ACL
        static const bool enabled = [] {
            char value[2]{};
            return GetEnvironmentVariableA("DX12_USE_ACL_ANIMATION", value, sizeof(value)) == 1 && value[0] == '1';
        }();
        return enabled;
#else
        return false;
#endif
    }

    std::unique_ptr<AclDecompressor> BuildAndRegister(const VmdAnimation& animation, std::string& error)
    {
        if (!IsEnabled())
        {
            error = "ACL animation is disabled";
            return nullptr;
        }
        AclCompressor compressor;
        CompressedAnimation compressed;
        if (!compressor.Compress(animation, CompressionSettings{}, compressed))
        {
            error = compressor.GetLastError();
            return nullptr;
        }
        auto decompressor = std::make_unique<AclDecompressor>();
        if (!decompressor->Load(compressed))
        {
            error = "Failed to load the compressed VMD animation";
            return nullptr;
        }
        decompressor->RegisterTracks(animation);
        return decompressor;
    }

    void Unregister(const VmdAnimation& animation)
    {
        for (const auto& pair : animation.BoneTracks)
        {
            UnregisterVmdCompressedTrack(&pair.second);
        }
        for (const auto& pair : animation.MorphTracks)
        {
            UnregisterVmdCompressedTrack(&pair.second);
        }
    }

} // namespace ACLCompression
