#pragma once

// VMD アニメーションを ACL（Animation Compression Library）で圧縮・展開する。
// エンジンのヘッダー（Windows / DirectX）を含めない：ACL / RTM のヘッダーと Windows の min / max マクロが
// 衝突しないよう、fbxaclclip と同じくプリコンパイル済みヘッダーを使わないソースで実装している。
// 1 サンプル = 1 フレーム（1/30 秒）。VMD のキーフレームを整数フレームごとに焼いたものを入力にする。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace AnimationCompression
{
    struct VmdBoneSample
    {
        float Rotation[4]{0, 0, 0, 1}; // x, y, z, w
        float Position[3]{0, 0, 0};
    };

    struct VmdClipBuildInput
    {
        uint32_t SampleCount = 0;                      // 最大フレーム + 1
        std::vector<std::vector<VmdBoneSample>> Bones; // [トラック][フレーム]
        std::vector<std::vector<float>> Morphs;        // [トラック][フレーム]
        // ACL に渡す許容誤差
        float PositionPrecision = 0.001f;
        float MorphPrecision = 0.0001f;
        // 展開結果が元のサンプルからこれ以上ずれたら、圧縮を採用しない
        double MaxPositionError = 0.01;
        double MaxRotationErrorDegrees = 0.5;
        double MaxMorphError = 0.001;
    };

    struct VmdClipStatistics
    {
        size_t RawBytes = 0;
        size_t CompressedBytes = 0;
        uint32_t Samples = 0;
        double MaxPositionError = 0;
        double MaxRotationErrorDegrees = 0;
        double MaxMorphError = 0;
    };

    class VmdAclClip
    {
      public:
        VmdAclClip();
        ~VmdAclClip();
        VmdAclClip(VmdAclClip&&) noexcept;
        VmdAclClip& operator=(VmdAclClip&&) noexcept;
        VmdAclClip(const VmdAclClip&) = delete;
        VmdAclClip& operator=(const VmdAclClip&) = delete;

        // 圧縮して、整数フレームの展開結果が入力の許容誤差に収まることを確かめる。失敗したら LastError に理由が入る
        bool Build(const VmdClipBuildInput& input);

        // Serialize の結果から作り直す
        bool Deserialize(const uint8_t* data, size_t size);
        std::vector<uint8_t> Serialize() const;

        // frame は VMD のフレーム（小数可）。範囲外は両端にクランプする。展開の状態を持つので、同時には呼ばない
        bool SampleBone(uint32_t track, float frame, float rotation[4], float position[3]);
        bool SampleMorph(uint32_t track, float frame, float& value);

        uint32_t BoneCount() const;
        uint32_t MorphCount() const;
        uint32_t SampleCount() const;
        VmdClipStatistics GetStatistics() const;

        const std::string& LastError() const
        {
            return m_Error;
        }

      private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
        std::string m_Error;
    };
}
