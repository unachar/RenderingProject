#pragma once

#include "vmdanimationimpoter.h"
#include "vmdaclclip.h"
#include <vector>
#include <string>
#include <memory>
#include <cstdint>

// VMD アニメーションの ACL 圧縮。
//  ・Compress：ボーン / モーフのキーフレームを整数フレームごとに焼いて ACL で圧縮する。
//    IK の有効 / 無効（段階的に切り替わる値）は圧縮せず、元のキー列のまま使う。
//  ・実行時の入口：BuildAndRegister で圧縮して登録すると、SampleVmdBoneTrackCached / SampleVmdMorphTrackCached が
//    登録したトラックを ACL から読む（FBX の ACL と同じく、環境変数 DX12_USE_ACL_ANIMATION=1 のときだけ有効）。
//    誤差が許容を超えるアニメーションは登録せず、従来のサンプリングを使う。
//  ・元のキーフレームは IK・リターゲット・ルートモーションが読むので、メモリには残る（圧縮分が追加で載る）。
namespace ACLCompression
{
    // ACL compression settings
    struct CompressionSettings
    {
        // Quality level (0.0 = lowest, 1.0 = highest). 現在は未使用（ACL の既定の圧縮レベルを使う）
        float quality = 0.75f;

        // Maximum error threshold for rotation (degrees)
        float maxRotationErrorDegrees = 0.5f;

        // Maximum error threshold for translation (units)
        float maxTranslationError = 0.01f;

        // Maximum error threshold for scale (VMD はスケールを持たないので未使用)
        float maxScaleError = 0.001f;

        // Maximum error threshold for morph weights
        float maxMorphError = 0.001f;

        // フレームの間（0.5 フレーム）で、元のベジェ補間と圧縮後の線形補間がずれてよい量。超えたら採用しない
        float maxInterpolationRotationDegrees = 1.0f;
        float maxInterpolationTranslation = 0.05f;

        // Enable loop detection and optimization（現在は未使用。ループは範囲外でクランプする）
        bool enableLoopOptimization = true;

        // Rotation format: 0=quaternion, 1=rotation vector（現在は未使用）
        int rotationFormat = 0;
    };

    // Compressed animation data
    struct CompressedAnimation
    {
        // Metadata
        std::string name;
        uint32_t maxFrame = 0;
        float duration = 0.0f;
        uint32_t boneCount = 0;
        uint32_t morphCount = 0;

        // ACL compressed data (VmdAclClip::Serialize の結果)
        std::vector<uint8_t> compressedData;

        // Bone name to index mapping（トラック番号 = 並びの添字）
        std::vector<std::string> boneNames;

        // Morph names（トラック番号 = 並びの添字）
        std::vector<std::string> morphNames;

        // Compression statistics
        size_t originalSize = 0;
        size_t compressedSize = 0;
        float compressionRatio = 0.0f;
        float maxRotationError = 0.0f;
        float maxTranslationError = 0.0f;
    };

    // ACL compression interface
    class AclCompressor
    {
    public:
        AclCompressor();
        ~AclCompressor();

        // Compress a VMD animation
        bool Compress(const VmdAnimation& animation, const CompressionSettings& settings, CompressedAnimation& outCompressed);

        // Compress multiple animations
        bool CompressBatch(const std::vector<std::pair<std::string, const VmdAnimation*>>& animations,
                          const CompressionSettings& settings,
                          std::vector<CompressedAnimation>& outCompressed);

        // Get last error message
        const std::string& GetLastError() const { return m_lastError; }

        // Get compression statistics
        struct Statistics
        {
            size_t totalOriginalSize = 0;
            size_t totalCompressedSize = 0;
            float averageCompressionRatio = 0.0f;
            float averageRotationError = 0.0f;
            float averageTranslationError = 0.0f;
        };
        Statistics GetStatistics() const;

    private:
        std::string m_lastError;
        Statistics m_stats;
        uint32_t m_compressedCount = 0;
    };

    // ACL decompressor for runtime
    class AclDecompressor : public VmdCompressedTrackSource
    {
    public:
        AclDecompressor();
        ~AclDecompressor() override;

        // Load compressed animation
        bool Load(const CompressedAnimation& compressed);

        // Sample bone transform at given frame
        bool SampleBoneTransform(const std::string& boneName, float frame,
                                DirectX::XMVECTOR& outRotation, DirectX::XMVECTOR& outPosition) const;

        // Sample all bones at given frame
        bool SampleAllBones(float frame,
                           std::vector<DirectX::XMVECTOR>& outRotations,
                           std::vector<DirectX::XMVECTOR>& outPositions) const;

        // Sample morph weight
        float SampleMorph(const std::string& morphName, float frame) const;

        // トラック番号での取得（見つからなければ UINT32_MAX）
        uint32_t FindBoneTrack(const std::string& boneName) const;
        uint32_t FindMorphTrack(const std::string& morphName) const;

        // VmdCompressedTrackSource
        bool SampleBoneTrack(uint32_t track, float frame, aiQuaternion& rotation, aiVector3D& position) override;
        bool SampleMorphTrack(uint32_t track, float frame, float& value) override;

        // animation のキー列を、このデコーダーのトラックとして登録する（Sample*Cached が使う）
        void RegisterTracks(const VmdAnimation& animation);

        // Get animation info
        uint32_t GetMaxFrame() const { return m_maxFrame; }
        float GetDuration() const { return m_duration; }
        const std::vector<std::string>& GetBoneNames() const { return m_boneNames; }
        const std::vector<std::string>& GetMorphNames() const { return m_morphNames; }

        // Get compression info
        size_t GetCompressedSize() const { return m_compressedSize; }
        float GetCompressionRatio() const { return m_compressionRatio; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        // RegisterTracks で登録したキー列（破棄時に登録を解除する。キー列の中身は読まない）
        std::vector<const void*> m_registeredKeys;
        uint32_t m_maxFrame = 0;
        float m_duration = 0.0f;
        std::vector<std::string> m_boneNames;
        std::vector<std::string> m_morphNames;
        size_t m_compressedSize = 0;
        float m_compressionRatio = 0.0f;
    };

    // 実行時の入口 ---------------------------------------------------------------

    // DX12_USE_ACL_ANIMATION=1 で、ACL が有効なビルドのとき true
    bool IsEnabled();

    // animation を圧縮して展開器を作り、トラックを登録する。失敗（無効 / 誤差超過など）は nullptr で、理由が error に入る。
    // 戻り値の寿命が登録の寿命：破棄する前に Unregister を呼ぶこと。animation のキー列を動かす前にも解除する。
    std::unique_ptr<AclDecompressor> BuildAndRegister(const VmdAnimation& animation, std::string& error);

    // animation のトラックの登録を解除する（未登録でもよい）
    void Unregister(const VmdAnimation& animation);

} // namespace ACLCompression
