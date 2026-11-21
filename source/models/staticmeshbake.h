#pragma once
#include "staticmodel.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// =====================================================================================================
// StaticMeshBake：静的モデルの事前ベイク（Data/Cache/Models/Static/*.smbake）
//  モデルの配置・シーンの読み込みのたびに行っていた CPU 処理を、1 回だけ行ってバイナリで保存する。
//   ・Assimp / PMX の読み込み、三角形化・法線生成（aiProcess_*）
//   ・インデックスの頂点キャッシュ / オーバードロー最適化（meshoptimizer）
//   ・LOD 4 段の簡略化（meshopt_simplify）、輪郭線（TEO）メッシュ 4 種の生成
//   ・テクスチャの探索（候補パスの存在確認）、埋め込みテクスチャの取り出し、リソースマップ
//  読み込みはファイル 1 回の読み込み（DirectStorage）だけで、頂点・インデックスは DirectStorage で GPU へ転送する。
//  元ファイルの大きさ・更新時刻・変換設定・形式の版が一致しないベイクは使わない（読み込み直してベイクし直す）。
// =====================================================================================================
namespace StaticMeshBake
{
    inline constexpr uint32_t Version = 1;
    inline constexpr uint32_t LodStreams = StaticMeshData::LodCount - 1;

    struct TextureSource
    {
        enum Kind : uint8_t
        {
            Default = 0,  // 既定のテクスチャ
            File = 1,     // Path（UTF-8）のファイル
            Embedded = 2, // モデルに埋め込まれた画像（Name で登録、Bytes が画像ファイルの中身）
        };
        uint8_t Type = Default;
        std::string Path;
        std::string Name;
        std::vector<uint8_t> Bytes;
    };

    struct Mesh
    {
        int MaterialIndex = -1;
        std::string MeshName;
        std::string MaterialName;
        float MaterialPartId = 10.0f;
        uint32_t SemanticFlags = 0;
        std::string SemanticKey;
        bool DefaultToonOutlineEnabled = true;
        TextureSource Texture;
        std::vector<StaticModelVertex> Vertices;
        std::vector<uint32_t> Indices;
        std::array<std::vector<uint32_t>, LodStreams> LodIndices;
        std::array<std::vector<StaticModelVertex>, kToonOutlineModeCount> TeoVertices;
        std::array<std::vector<uint32_t>, kToonOutlineModeCount> TeoIndices;
    };

    struct Model
    {
        std::vector<Mesh> Meshes;
        XMFLOAT3 AabbCenter{0.0f, 0.0f, 0.0f};
        XMFLOAT3 AabbExtents{0.5f, 0.5f, 0.5f};
        std::string ResourceMap; // ModelResourceMap::Write の出力（ノード・マテリアル）
    };

    std::filesystem::path BakePath(const std::filesystem::path& source, bool isConvert);

    // ベイクを読む（先読み済みならそれを使う）。無い・古い・壊れているなら false
    bool Load(const char* fileName, bool isConvert, Model& model);
    // ベイクを書く。シリアライズは呼び出したスレッドで行い、ファイルへの書き込みは裏で行う
    void StoreAsync(const char* fileName, bool isConvert, const Model& model);
    // 有効なベイクがあるか（ヘッダーだけ読む）
    bool IsValid(const std::filesystem::path& source, bool isConvert);

    // シーンの読み込み前に、使うモデルのベイクを並列に先読みする（ファイル → メモリ、DirectStorage）
    void Prefetch(const std::vector<std::pair<std::string, bool>>& models);
    void DropPrefetched();

    // ---------------------------------------------------------------- 事前ベイク（裏で一括）
    // CPU だけで読み込む関数（StaticModelResource::ImportCpu）。ワーカースレッドから呼ばれる
    using CpuImporter = std::function<bool(const char* fileName, bool isConvert, Model& model, std::string& error)>;
    void SetCpuImporter(CpuImporter importer);
    // folder 以下のモデル（.fbx / .vrm / .pmx / .gltf / .glb）のうち、ベイクが無い・古いものを裏でベイクする
    void BakeFolderAsync(const std::filesystem::path& folder, bool isConvert);
    bool IsSupportedSource(const std::filesystem::path& path);

    struct Statistics
    {
        uint64_t Hits = 0;          // ベイクから読み込んだ
        uint64_t Misses = 0;        // 無い / 古い → 元ファイルから読み込んだ
        uint64_t Rejected = 0;      // 壊れている・形式違い
        uint64_t Stores = 0;
        uint64_t StoreFailures = 0;
        uint64_t PrefetchRequests = 0;
        uint64_t PrefetchHits = 0;
        uint64_t BytesRead = 0;
        uint64_t BytesWritten = 0;
        double LoadMilliseconds = 0.0;   // ベイクの読み込み（ファイル → CPU）
        double ImportMilliseconds = 0.0; // 元ファイルからの CPU 読み込み（ベイクが無かったとき）
        uint32_t BackgroundQueued = 0;
        uint32_t BackgroundDone = 0;
        uint32_t BackgroundFailed = 0;
        bool BackgroundRunning = false;
        std::string LastError;
    };
    Statistics GetStatistics();
    void AddImportTime(double milliseconds);
    void DrawDebug();
    void Shutdown();
} // namespace StaticMeshBake
