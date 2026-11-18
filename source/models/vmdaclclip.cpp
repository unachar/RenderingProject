#include "vmdaclclip.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <malloc.h>
#include <new>
#include <unordered_map>

#if RENDERINGPROJECT_USE_ACL
#include <acl/compression/compress.h>
#include <acl/compression/track_array.h>
#include <acl/compression/transform_error_metrics.h>
#include <acl/core/iallocator.h>
#include <acl/core/track_writer.h>
#include <acl/decompression/decompress.h>
#endif

namespace AnimationCompression
{
    namespace
    {
#if RENDERINGPROJECT_USE_ACL
        constexpr float kSampleRate = 30.0f; // 1 サンプル = 1 フレーム
        constexpr uint32_t kMagic = 0x31434156u; // 'VAC1'

        struct SerializedHeader
        {
            uint32_t Magic = kMagic;
            uint32_t Samples = 0;
            uint32_t BoneCount = 0;
            uint32_t MorphCount = 0;
            uint32_t BoneBytes = 0;
            uint32_t MorphBytes = 0;
        };

        bool FiniteSample(const VmdBoneSample& sample)
        {
            for (const float value : sample.Rotation)
            {
                if (!std::isfinite(value))
                {
                    return false;
                }
            }
            for (const float value : sample.Position)
            {
                if (!std::isfinite(value))
                {
                    return false;
                }
            }
            return true;
        }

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

        // SDK のアロケーターは null を想定しているので、確保に失敗したら例外にする。部分的な圧縮の途中で
        // 例外が出ても、SDK が解放し損ねた一時メモリはここで回収する（fbxaclclip と同じ方針）。
        class ClipAllocator : public acl::iallocator
        {
          public:
            ~ClipAllocator() override
            {
                for (const auto& allocation : m_Allocations)
                {
                    _aligned_free(allocation.first);
                }
            }

            void* allocate(size_t bytes, size_t alignment) override
            {
                constexpr size_t MaxBytes = 512ull * 1024 * 1024;
                if (bytes > MaxBytes - m_Bytes)
                {
                    throw std::bad_alloc();
                }
                void* memory = _aligned_malloc(bytes, (std::max)(alignment, sizeof(void*)));
                if (!memory)
                {
                    throw std::bad_alloc();
                }
                try
                {
                    m_Allocations.emplace(memory, bytes);
                }
                catch (...)
                {
                    _aligned_free(memory);
                    throw;
                }
                m_Bytes += bytes;
                return memory;
            }

            void deallocate(void* memory, size_t) override
            {
                const auto found = m_Allocations.find(memory);
                if (found != m_Allocations.end())
                {
                    m_Bytes -= found->second;
                    _aligned_free(memory);
                    m_Allocations.erase(found);
                }
            }

          private:
            std::unordered_map<void*, size_t> m_Allocations;
            size_t m_Bytes = 0;
        };

        struct BoneDecompressionSettings : acl::default_transform_decompression_settings
        {
            static constexpr bool disable_fp_exeptions()
            {
                return true;
            }
        };

        struct MorphDecompressionSettings : acl::default_scalar_decompression_settings
        {
            static constexpr bool disable_fp_exeptions()
            {
                return true;
            }
        };

        struct BoneWriter : acl::track_writer
        {
            float Rotation[4]{0, 0, 0, 1};
            float Position[3]{0, 0, 0};

            static constexpr bool skip_all_scales()
            {
                return true;
            }

            void RTM_SIMD_CALL write_rotation(uint32_t, rtm::quatf_arg0 rotation)
            {
                Rotation[0] = rtm::quat_get_x(rotation);
                Rotation[1] = rtm::quat_get_y(rotation);
                Rotation[2] = rtm::quat_get_z(rotation);
                Rotation[3] = rtm::quat_get_w(rotation);
            }

            void RTM_SIMD_CALL write_translation(uint32_t, rtm::vector4f_arg0 position)
            {
                Position[0] = rtm::vector_get_x(position);
                Position[1] = rtm::vector_get_y(position);
                Position[2] = rtm::vector_get_z(position);
            }
        };

        struct MorphWriter : acl::track_writer
        {
            float Value = 0;

            void RTM_SIMD_CALL write_float1(uint32_t, rtm::scalarf_arg0 value)
            {
                Value = rtm::scalar_cast(value);
            }
        };
#endif
    }

    struct VmdAclClip::Impl
    {
        VmdClipStatistics Statistics;
        uint32_t Samples = 0;
        uint32_t Bones = 0;
        uint32_t Morphs = 0;
#if RENDERINGPROJECT_USE_ACL
        ClipAllocator Allocator;
        void* BoneBuffer = nullptr;
        size_t BoneBytes = 0;
        void* MorphBuffer = nullptr;
        size_t MorphBytes = 0;
        const acl::compressed_tracks* BoneTracks = nullptr;
        const acl::compressed_tracks* MorphTracks = nullptr;
        acl::decompression_context<BoneDecompressionSettings> BoneContext;
        acl::decompression_context<MorphDecompressionSettings> MorphContext;

        ~Impl()
        {
            if (BoneBuffer)
            {
                Allocator.deallocate(BoneBuffer, BoneBytes);
            }
            if (MorphBuffer)
            {
                Allocator.deallocate(MorphBuffer, MorphBytes);
            }
        }

        float ClampedTime(float frame) const
        {
            return std::clamp(frame, 0.0f, float(Samples - 1)) / kSampleRate;
        }

        void DecodeBone(uint32_t track, float frame, BoneWriter& writer)
        {
            BoneContext.seek(ClampedTime(frame), acl::sample_rounding_policy::none);
            BoneContext.decompress_track(track, writer);
        }

        void DecodeMorph(uint32_t track, float frame, MorphWriter& writer)
        {
            MorphContext.seek(ClampedTime(frame), acl::sample_rounding_policy::none);
            MorphContext.decompress_track(track, writer);
        }

        // 圧縮済みのバッファ（所有する）からコンテキストを作る
        bool InitializeContexts()
        {
            if (BoneTracks)
            {
                if (BoneTracks->is_valid(true).any() || !BoneContext.initialize(*BoneTracks))
                {
                    return false;
                }
                BoneContext.set_looping_policy(acl::sample_looping_policy::clamp);
            }
            if (MorphTracks)
            {
                if (MorphTracks->is_valid(true).any() || !MorphContext.initialize(*MorphTracks))
                {
                    return false;
                }
                MorphContext.set_looping_policy(acl::sample_looping_policy::clamp);
            }
            return true;
        }
#endif
    };

    VmdAclClip::VmdAclClip() = default;
    VmdAclClip::~VmdAclClip() = default;
    VmdAclClip::VmdAclClip(VmdAclClip&&) noexcept = default;
    VmdAclClip& VmdAclClip::operator=(VmdAclClip&&) noexcept = default;

    bool VmdAclClip::Build(const VmdClipBuildInput& input)
    {
        m_Impl.reset();
        m_Error = "Invalid or unsupported VMD clip";
#if RENDERINGPROJECT_USE_ACL
        const uint64_t trackCount = uint64_t(input.Bones.size()) + input.Morphs.size();
        if (input.SampleCount == 0 || trackCount == 0 || trackCount > 8192 ||
            uint64_t(input.SampleCount) * trackCount > 4000000)
        {
            m_Error = "VMD clip size is outside the ACL budget";
            return false;
        }
        for (const auto& track : input.Bones)
        {
            if (track.size() != input.SampleCount)
            {
                return false;
            }
        }
        for (const auto& track : input.Morphs)
        {
            if (track.size() != input.SampleCount)
            {
                return false;
            }
        }
        try
        {
            auto candidate = std::make_unique<Impl>();
            candidate->Samples = input.SampleCount;
            candidate->Bones = uint32_t(input.Bones.size());
            candidate->Morphs = uint32_t(input.Morphs.size());
            candidate->Statistics.Samples = input.SampleCount;
            candidate->Statistics.RawBytes = size_t(input.SampleCount) * input.Bones.size() * sizeof(VmdBoneSample) +
                                             size_t(input.SampleCount) * input.Morphs.size() * sizeof(float);
            const uint32_t samples = input.SampleCount;

            if (!input.Bones.empty())
            {
                acl::track_array_qvvf raw(candidate->Allocator, uint32_t(input.Bones.size()));
                for (uint32_t index = 0; index < input.Bones.size(); ++index)
                {
                    acl::track_desc_transformf description;
                    description.output_index = index;
                    description.parent_index = acl::k_invalid_track_index;
                    description.precision = input.PositionPrecision;
                    description.shell_distance = 1.0f;
                    auto track = acl::track_qvvf::make_reserve(description, candidate->Allocator, samples, kSampleRate);
                    for (uint32_t sample = 0; sample < samples; ++sample)
                    {
                        const auto& source = input.Bones[index][sample];
                        if (!FiniteSample(source))
                        {
                            m_Error = "Nonfinite VMD bone sample";
                            return false;
                        }
                        track[sample] = rtm::qvv_set(
                            rtm::quat_normalize(rtm::quat_set(source.Rotation[0], source.Rotation[1],
                                                              source.Rotation[2], source.Rotation[3])),
                            rtm::vector_set(source.Position[0], source.Position[1], source.Position[2]),
                            rtm::vector_set(1.0f));
                    }
                    raw[index] = std::move(track);
                }
                raw.set_looping_policy(acl::sample_looping_policy::clamp);
                auto settings = acl::get_default_compression_settings();
                settings.optimize_loops = false;
                acl::qvvf_transform_error_metric metric;
                settings.error_metric = &metric;
                acl::output_stats statistics;
                acl::compressed_tracks* compressed = nullptr;
                const auto error = acl::compress_track_list(candidate->Allocator, raw, settings, compressed, statistics);
                if (error.any())
                {
                    m_Error = error.c_str();
                    return false;
                }
                candidate->BoneBuffer = compressed;
                candidate->BoneTracks = compressed;
                candidate->BoneBytes = compressed ? compressed->get_size() : 0;
            }

            if (!input.Morphs.empty())
            {
                acl::track_array_float1f raw(candidate->Allocator, uint32_t(input.Morphs.size()));
                for (uint32_t index = 0; index < input.Morphs.size(); ++index)
                {
                    acl::track_desc_scalarf description;
                    description.output_index = index;
                    description.precision = input.MorphPrecision;
                    auto track = acl::track_float1f::make_reserve(description, candidate->Allocator, samples, kSampleRate);
                    for (uint32_t sample = 0; sample < samples; ++sample)
                    {
                        const float value = input.Morphs[index][sample];
                        if (!std::isfinite(value))
                        {
                            m_Error = "Nonfinite VMD morph sample";
                            return false;
                        }
                        track[sample] = value;
                    }
                    raw[index] = std::move(track);
                }
                raw.set_looping_policy(acl::sample_looping_policy::clamp);
                const auto settings = acl::get_default_compression_settings();
                acl::output_stats statistics;
                acl::compressed_tracks* compressed = nullptr;
                const auto error = acl::compress_track_list(candidate->Allocator, raw, settings, compressed, statistics);
                if (error.any())
                {
                    m_Error = error.c_str();
                    return false;
                }
                candidate->MorphBuffer = compressed;
                candidate->MorphTracks = compressed;
                candidate->MorphBytes = compressed ? compressed->get_size() : 0;
            }

            if (!candidate->InitializeContexts())
            {
                m_Error = "Invalid ACL compression output";
                return false;
            }
            candidate->Statistics.CompressedBytes = candidate->BoneBytes + candidate->MorphBytes;

            // 整数フレームの展開結果を、入力のサンプルと比べる
            for (uint32_t sample = 0; sample < samples; ++sample)
            {
                for (uint32_t index = 0; index < input.Bones.size(); ++index)
                {
                    BoneWriter writer;
                    candidate->DecodeBone(index, float(sample), writer);
                    const auto& source = input.Bones[index][sample];
                    const double positionError = PositionError(writer.Position, source.Position);
                    const double rotationError = RotationErrorDegrees(writer.Rotation, source.Rotation);
                    if (!std::isfinite(positionError) || !std::isfinite(rotationError) ||
                        positionError > input.MaxPositionError || rotationError > input.MaxRotationErrorDegrees)
                    {
                        m_Error = "ACL VMD bone error exceeds acceptance limits";
                        return false;
                    }
                    candidate->Statistics.MaxPositionError =
                        (std::max)(candidate->Statistics.MaxPositionError, positionError);
                    candidate->Statistics.MaxRotationErrorDegrees =
                        (std::max)(candidate->Statistics.MaxRotationErrorDegrees, rotationError);
                }
                for (uint32_t index = 0; index < input.Morphs.size(); ++index)
                {
                    MorphWriter writer;
                    candidate->DecodeMorph(index, float(sample), writer);
                    const double error = std::abs(double(writer.Value) - input.Morphs[index][sample]);
                    if (!std::isfinite(error) || error > input.MaxMorphError)
                    {
                        m_Error = "ACL VMD morph error exceeds acceptance limits";
                        return false;
                    }
                    candidate->Statistics.MaxMorphError = (std::max)(candidate->Statistics.MaxMorphError, error);
                }
            }
            m_Impl = std::move(candidate);
            m_Error.clear();
            return true;
        }
        catch (const std::bad_alloc&)
        {
            m_Error = "ACL VMD clip allocation failed";
            return false;
        }
#else
        (void)input;
        m_Error = "ACL is disabled in this build";
        return false;
#endif
    }

    std::vector<uint8_t> VmdAclClip::Serialize() const
    {
        std::vector<uint8_t> bytes;
#if RENDERINGPROJECT_USE_ACL
        if (!m_Impl)
        {
            return bytes;
        }
        SerializedHeader header;
        header.Samples = m_Impl->Samples;
        header.BoneCount = m_Impl->Bones;
        header.MorphCount = m_Impl->Morphs;
        header.BoneBytes = uint32_t(m_Impl->BoneBytes);
        header.MorphBytes = uint32_t(m_Impl->MorphBytes);
        bytes.resize(sizeof(header) + m_Impl->BoneBytes + m_Impl->MorphBytes);
        std::memcpy(bytes.data(), &header, sizeof(header));
        if (m_Impl->BoneBuffer)
        {
            std::memcpy(bytes.data() + sizeof(header), m_Impl->BoneBuffer, m_Impl->BoneBytes);
        }
        if (m_Impl->MorphBuffer)
        {
            std::memcpy(bytes.data() + sizeof(header) + m_Impl->BoneBytes, m_Impl->MorphBuffer, m_Impl->MorphBytes);
        }
#endif
        return bytes;
    }

    bool VmdAclClip::Deserialize(const uint8_t* data, size_t size)
    {
        m_Impl.reset();
        m_Error = "Invalid serialized VMD clip";
#if RENDERINGPROJECT_USE_ACL
        SerializedHeader header;
        if (!data || size < sizeof(header))
        {
            return false;
        }
        std::memcpy(&header, data, sizeof(header));
        if (header.Magic != kMagic || header.Samples == 0 ||
            sizeof(header) + uint64_t(header.BoneBytes) + header.MorphBytes != size ||
            (header.BoneCount == 0) != (header.BoneBytes == 0) || (header.MorphCount == 0) != (header.MorphBytes == 0))
        {
            return false;
        }
        try
        {
            auto candidate = std::make_unique<Impl>();
            candidate->Samples = header.Samples;
            candidate->Bones = header.BoneCount;
            candidate->Morphs = header.MorphCount;
            candidate->Statistics.Samples = header.Samples;
            candidate->Statistics.CompressedBytes = size_t(header.BoneBytes) + header.MorphBytes;
            auto restore = [&](const uint8_t* source, uint32_t bytes, void*& buffer, size_t& bufferBytes,
                               const acl::compressed_tracks*& tracks, acl::track_type8 type, uint32_t count) {
                if (bytes == 0)
                {
                    return true;
                }
                buffer = candidate->Allocator.allocate(bytes, 16); // ACL は 16 バイト境界を要求する
                bufferBytes = bytes;
                std::memcpy(buffer, source, bytes);
                tracks = acl::make_compressed_tracks(buffer);
                return tracks && tracks->get_track_type() == type && tracks->get_num_tracks() == count &&
                       tracks->get_num_samples_per_track() == header.Samples;
            };
            if (!restore(data + sizeof(header), header.BoneBytes, candidate->BoneBuffer, candidate->BoneBytes,
                         candidate->BoneTracks, acl::track_type8::qvvf, header.BoneCount) ||
                !restore(data + sizeof(header) + header.BoneBytes, header.MorphBytes, candidate->MorphBuffer,
                         candidate->MorphBytes, candidate->MorphTracks, acl::track_type8::float1f, header.MorphCount) ||
                !candidate->InitializeContexts())
            {
                return false;
            }
            m_Impl = std::move(candidate);
            m_Error.clear();
            return true;
        }
        catch (const std::bad_alloc&)
        {
            m_Error = "ACL VMD clip allocation failed";
            return false;
        }
#else
        (void)data;
        (void)size;
        m_Error = "ACL is disabled in this build";
        return false;
#endif
    }

    bool VmdAclClip::SampleBone(uint32_t track, float frame, float rotation[4], float position[3])
    {
#if RENDERINGPROJECT_USE_ACL
        if (!m_Impl || track >= m_Impl->Bones || !std::isfinite(frame))
        {
            return false;
        }
        try
        {
            BoneWriter writer;
            m_Impl->DecodeBone(track, frame, writer);
            std::memcpy(rotation, writer.Rotation, sizeof(writer.Rotation));
            std::memcpy(position, writer.Position, sizeof(writer.Position));
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
#else
        (void)track;
        (void)frame;
        (void)rotation;
        (void)position;
        return false;
#endif
    }

    bool VmdAclClip::SampleMorph(uint32_t track, float frame, float& value)
    {
#if RENDERINGPROJECT_USE_ACL
        if (!m_Impl || track >= m_Impl->Morphs || !std::isfinite(frame))
        {
            return false;
        }
        try
        {
            MorphWriter writer;
            m_Impl->DecodeMorph(track, frame, writer);
            value = writer.Value;
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
#else
        (void)track;
        (void)frame;
        (void)value;
        return false;
#endif
    }

    uint32_t VmdAclClip::BoneCount() const
    {
        return m_Impl ? m_Impl->Bones : 0;
    }

    uint32_t VmdAclClip::MorphCount() const
    {
        return m_Impl ? m_Impl->Morphs : 0;
    }

    uint32_t VmdAclClip::SampleCount() const
    {
        return m_Impl ? m_Impl->Samples : 0;
    }

    VmdClipStatistics VmdAclClip::GetStatistics() const
    {
        return m_Impl ? m_Impl->Statistics : VmdClipStatistics{};
    }
}
