#include "pch.h"
#include "vertexdeformation.h"
#include "vertexdeformationmath.h"
#include "componentmanager.h"
#include "graphicsdevice.h"
#include "modelmanager.h"
#include "materialmanager.h"
#include "texturemanager.h"
#include "frameconstants.h"
#include "world.h"
#include "renderprofiler.h"
#include "rendertypes.h"
#include "meshdispatch.h"
#include "meshshaderpipeline.h"
#include "gpuscene/gpuscenechanges.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "transformmath.h"
#include "proceduralcomponents.h"
#include "proceduralscene.h"
#include <map>
#include <unordered_map>
#include <set>
#include <tuple>
#include <cmath>
#include <bit>
#include <cfloat>

namespace
{
    using GeometryKey = tuple<EntityID, UINT, int>;
    constexpr UINT kPrimitiveMesh = UINT_MAX;
    constexpr UINT kFrameCount = 3;
    constexpr UINT kConstantSize = 256;

    struct MotionConstants
    {
        XMFLOAT4 AmplitudeAndPhase{};
        XMFLOAT4 Parameters{}; // 空間周波数、ノイズ時刻、方式、シードのビット列。
    };

    struct Constants
    {
        MotionConstants Current;
        MotionConstants Previous;
        XMUINT4 Geometry{};
        XMFLOAT4 Displacement{}; // amplitude, current U, current V, previous U
        XMFLOAT4 DisplacementPrevious{}; // previous V, shared plane edge subdivisions
        // リアルタイム計算：プログラムのテクスチャ表の番号、高さの格子の先頭（要素）、格子の一辺（grid + 3）
        XMUINT4 Realtime{};
        XMFLOAT4 RealtimeTime{}; // x = Time ノードの値
    };

    static_assert(sizeof(Constants) <= kConstantSize);

    // ---- チャンク Plane のタイル用プール ----
    // 同じ Plane・同じ頂点数（= 同じ LOD）のタイルをスロット単位で 1 つのバッファに詰める。
    // スロットはメッシュレット境界（192 頂点）に揃えるので、「全体のメッシュレット番号 = スロット先頭 + ローカル番号」
    // で頂点も境界も引ける（シェーダーの MeshIndexMode 4）。
    struct TilePool
    {
        ComPtr<ID3D12Resource> Vertices;
        ComPtr<ID3D12Resource> Bounds;
        UINT SlotMeshlets = 0;
        UINT Capacity = 0;
        vector<uint8_t> Used;
    };

    struct PoolSlot
    {
        shared_ptr<TilePool> Pool;
        UINT Index = 0;
        ~PoolSlot()
        {
            if (Pool && Index < Pool->Used.size())
            {
                Pool->Used[Index] = 0;
            }
        }
    };

    constexpr UINT kMeshletVertices = MeshDispatch::TrianglesPerMeshlet * 3;
    constexpr UINT64 kBoundsStride = 2 * sizeof(XMFLOAT4);

    struct FrameGeometry
    {
        ComPtr<ID3D12Resource> Base;
        ComPtr<ID3D12Resource> HeightMap;
        ComPtr<ID3D12Resource> Current;
        ComPtr<ID3D12Resource> Previous;
        ComPtr<ID3D12Resource> MeshletBounds;
        bool MeshletBoundsValid = false;
        ComPtr<ID3D12Resource> ConstantBuffer;
        D3D12_VERTEX_BUFFER_VIEW View{};
        UINT64 Revision = 0;
        UINT64 SharedGeneration = 0;
        UINT64 TextureContentRevision = 0;
        UINT ResidentMip = 0;
        int StaticTexture = -1;
        float StaticScale = 0;
        UINT StaticEdgeGrid = 0;
        XMFLOAT2 StaticOffset{};
        bool StaticWorld = false;
        shared_ptr<PoolSlot> Slot;
        UINT64 VertexOffset = 0;
        UINT64 BoundsOffset = 0;
        UINT PoolMeshletBase = 0;
    };

    struct History
    {
        UINT64 BaseAddress = 0;
        MotionConstants Motion{};
        double Time = 0;
        bool Valid = false;
    };

    array<map<GeometryKey, FrameGeometry>, kFrameCount> g_Frames;
    map<pair<EntityID, UINT>, vector<shared_ptr<TilePool>>> g_TilePools;

    // ピクセル単位の細部法線用（最後に作ったジオメトリの高さマップ / UV オフセット / 頂点間隔）
    struct PixelDetail
    {
        XMFLOAT4 Detail0{-1.0f, 0.0f, 0.0f, 0.0f};
        XMFLOAT4 Detail1{};
    };
    map<GeometryKey, PixelDetail> g_PixelDetails;

    constexpr UINT kConstantPageEntries = 256; // 64KB / 256B
    struct ConstantRing
    {
        vector<ComPtr<ID3D12Resource>> Pages;
        vector<UINT8*> Mapped;
        UINT Cursor = 0;
    };
    array<ConstantRing, kFrameCount> g_ConstantRings;
    map<GeometryKey, FrameGeometry> g_SharedGeometry;
    uint64_t g_NextSharedGeneration = 0;
    map<GeometryKey, History> g_History;
    ComPtr<ID3D12RootSignature> g_Root;
    ComPtr<ID3D12PipelineState> g_Pipeline;
    ComPtr<ID3D12PipelineState> g_MeshletBoundsPipeline;
    // ディスプレイスメントのリアルタイム計算（VertexDeformationCS を DEFORMATION_REALTIME でコンパイル）
    //  g_LatticePipeline：格子点ごとに式を評価（BuildHeightLattice）、g_RealtimePipeline：格子から頂点を作る（main）
    ComPtr<ID3D12PipelineState> g_RealtimePipeline;
    ComPtr<ID3D12PipelineState> g_LatticePipeline;
    // 高さの格子（float、このフレームのリアルタイム計算のディスパッチ全部で共有。各ディスパッチは別の範囲を使う）
    ComPtr<ID3D12Resource> g_LatticeScratch;
    UINT64 g_LatticeCapacity = 0; // 要素数
    UINT64 g_LatticeCursor = 0;   // このフレームに割り当てた要素数
    // 大きくしたときの古いバッファ。記録済みのフレームが GPU で終わるまで（kFrameCount 回のフラッシュ）残す
    vector<pair<UINT64, ComPtr<ID3D12Resource>>> g_RetiredLattice;
    UINT64 g_FlushCount = 0;

    bool RealtimePipelinesReady()
    {
        return g_RealtimePipeline && g_LatticePipeline;
    }
    UINT g_FrameIndex = 0;
    UINT g_Dispatches = 0;
    UINT64 g_Revision = 0;
    bool g_HasDisplacedPlane = false;
    // Nanite（動的テッセレーション）で描けるかの前回の判定。変わったら GPU シーンの登録をやり直す。
    map<EntityID, bool> g_NativeDisplacement;

    // 細分化の頂点数の上限（Current / Previous × フレーム数ぶん確保するため控えめにする）
    constexpr UINT kFallbackVertexBudget = 196608; // 通常の頂点パスで描く場合（動く変位：3 フレーム × 前後で 6 倍持つ）
    // 静的な変位（スクロール / 頂点アニメーションなし）。共有キャッシュに 1 つだけ、Previous なしなので多めに使える
    //  1048576 頂点 × 48B ≒ 48MB。2 三角形の Plane なら 1 辺 256 分割（以前は 128 分割 = 1/4 の頂点数）
    constexpr UINT kStaticVertexBudget = 1048576;
    constexpr UINT kNativeVertexBudget = 65536;    // Nanite で描く場合（影 / レイトレーシング用）
    // Nanite 描画のチャンク Plane の影 / DXR BLAS 用上限（LOD0=256, LOD1=128, LOD2=64 を維持して
    // DXR 自己遮蔽を防ぎつつ、384/512 分割による VRAM 膨張・BLAS TDR を抑える）
    constexpr UINT kNativeChunkVertexBudget = 420000;
    constexpr UINT kMaxNativeChunkSubdivision = 256;
    // 1 三角形あたりの最大分割数（以前は 64。2048 の高さマップに対して 1 辺 64 分割では足りなかった）
    constexpr UINT kMaxSubdivision = 256;
    constexpr UINT kMaxChunkSubdivision = 512;
    // チャンク Plane（タイルごとに専用ジオメトリを持つ）の全タイル合計の頂点上限。
    //  4194304 頂点 × 48B ≒ 192MB。自動 LOD では遠いタイルの頂点が 1/4・1/16 になるので、その重みで割る
    constexpr UINT kChunkTotalVertexBudget = 4194304;
    constexpr UINT kChunkMinVertexBudget = 16384;
    // 六角ストキャスティック変位の分散保存ブレンド（norm >= 1/sqrt(3)）と Catmull-Rom のオーバーシュートを含む保守的な高さ範囲
    constexpr float kHexDisplacementMinFactor = -0.85f;
    constexpr float kHexDisplacementMaxFactor = 1.85f;
    constexpr float kGeneralDisplacementScaleFactor = 1.15f;

    // 三角形の UV 辺の平均長（細分化数をテクセル密度に合わせるため）。メッシュごとに一度だけ計算する。
    float AverageUvEdge(const StaticMeshData* mesh)
    {
        if (!mesh || mesh->CpuVertices.size() < 3)
        {
            return 0;
        }
        static unordered_map<const StaticMeshData*, pair<size_t, float>> cache;
        auto& entry = cache[mesh];
        if (entry.first == mesh->CpuVertices.size() && entry.second > 0)
        {
            return entry.second;
        }
        double total = 0;
        size_t count = 0;
        const auto& vertices = mesh->CpuVertices;
        for (size_t i = 0; i + 2 < vertices.size(); i += 3)
        {
            for (size_t edge = 0; edge < 3; ++edge)
            {
                const auto& a = vertices[i + edge].TexCoord;
                const auto& b = vertices[i + (edge + 1) % 3].TexCoord;
                const double du = double(b.x) - a.x;
                const double dv = double(b.y) - a.y;
                total += sqrt(du * du + dv * dv);
                ++count;
            }
        }
        entry = {vertices.size(), count ? static_cast<float>(total / count) : 0.0f};
        return entry.second;
    }

    // ---- 細分化した三角形のメッシュレット分割（不揃いな形）----
    // VertexDeformationCS の出力は 64 三角形ごとに 1 メッシュレット（境界・カリングの単位）になる。
    // 以前は 8 分割の小三角形がそのまま 1 メッシュレットで、三角形と菱形が規則的に並ぶタイル模様だった。
    // ここでは 32 分割の三角形ブロック（1024 三角形 = 16 メッシュレット）の中を、容量制約付きの重心ボロノイ分割
    // （Balzer 2009 の CCVT。各領域はちょうど 64 三角形）で不揃いな多角形に分けた表を作る。
    // 表は数通り用意し、CS がブロックごとに表と三角形の対称変換（頂点の入れ替え 6 通り）をハッシュで選ぶ。
    // 表の中身：スロット（メッシュレット × 64 + 番号）→ ブロック内の三角形番号（TriSubdivisionWeights と同じ並び）
    constexpr UINT kPartitionGrid = 32;
    constexpr UINT kPartitionFaces = kPartitionGrid * kPartitionGrid;
    constexpr UINT kPartitionRegionFaces = MeshDispatch::TrianglesPerMeshlet;
    constexpr UINT kPartitionRegions = kPartitionFaces / kPartitionRegionFaces;
    constexpr UINT kPartitionTables = 4;
    constexpr UINT kPartitionIterations = 6;
    static_assert(kPartitionFaces % kPartitionRegionFaces == 0);
    ComPtr<ID3D12Resource> g_MeshletPartition;

    struct PartitionLattice
    {
        vector<XMFLOAT2> Centroids;            // 格子座標（1 = 小三角形の脚の長さ）
        vector<vector<UINT>> Neighbors;        // 辺を共有する三角形
    };

    // VertexDeformationCS の TriSubdivisionWeights と同じ番号付け（行 r の先頭は r * (2g - r)、奇数番は逆向き）
    array<XMINT2, 3> PartitionFaceCorners(UINT face)
    {
        constexpr int grid = static_cast<int>(kPartitionGrid);
        int row = 0;
        while ((row + 1) * (2 * grid - row - 1) <= static_cast<int>(face))
        {
            ++row;
        }
        const int index = static_cast<int>(face) - row * (2 * grid - row);
        const int x = row;
        const int y = index / 2;
        if (index & 1)
        {
            return {XMINT2{x + 1, y}, XMINT2{x + 1, y + 1}, XMINT2{x, y + 1}};
        }
        return {XMINT2{x, y}, XMINT2{x + 1, y}, XMINT2{x, y + 1}};
    }

    PartitionLattice BuildPartitionLattice()
    {
        PartitionLattice lattice;
        lattice.Centroids.resize(kPartitionFaces);
        lattice.Neighbors.resize(kPartitionFaces);
        vector<array<XMINT2, 3>> corners(kPartitionFaces);
        for (UINT face = 0; face < kPartitionFaces; ++face)
        {
            corners[face] = PartitionFaceCorners(face);
            const auto& c = corners[face];
            lattice.Centroids[face] = {(c[0].x + c[1].x + c[2].x) / 3.0f, (c[0].y + c[1].y + c[2].y) / 3.0f};
        }
        const auto same = [](XMINT2 a, XMINT2 b) { return a.x == b.x && a.y == b.y; };
        for (UINT a = 0; a < kPartitionFaces; ++a)
        {
            for (UINT b = a + 1; b < kPartitionFaces; ++b)
            {
                int shared = 0;
                for (const auto& p : corners[a])
                {
                    for (const auto& q : corners[b])
                    {
                        shared += same(p, q) ? 1 : 0;
                    }
                }
                if (shared == 2)
                {
                    lattice.Neighbors[a].push_back(b);
                    lattice.Neighbors[b].push_back(a);
                }
            }
        }
        return lattice;
    }

    // 領域 region の連結成分（大きい順）
    vector<vector<UINT>> PartitionComponents(const PartitionLattice& lattice, const vector<UINT>& owner, UINT region)
    {
        vector<vector<UINT>> components;
        vector<uint8_t> visited(kPartitionFaces, 0);
        for (UINT start = 0; start < kPartitionFaces; ++start)
        {
            if (owner[start] != region || visited[start])
            {
                continue;
            }
            vector<UINT> component{start};
            visited[start] = 1;
            for (size_t cursor = 0; cursor < component.size(); ++cursor)
            {
                for (UINT next : lattice.Neighbors[component[cursor]])
                {
                    if (owner[next] == region && !visited[next])
                    {
                        visited[next] = 1;
                        component.push_back(next);
                    }
                }
            }
            components.push_back(std::move(component));
        }
        std::sort(components.begin(), components.end(),
                  [](const auto& a, const auto& b) { return a.size() > b.size(); });
        return components;
    }

    // 離散の CCVT では、まれに 1 三角形だけ他の領域に囲まれて飛び地になる。飛び地を囲んでいる領域へ渡し、
    // 代わりにその領域から、元の領域の本体に接する三角形（相手が分断されないもの）を 1 つもらって数を保つ
    bool RepairPartition(const PartitionLattice& lattice, vector<UINT>& owner)
    {
        for (UINT attempt = 0; attempt < kPartitionFaces; ++attempt)
        {
            UINT region = kPartitionRegions;
            vector<vector<UINT>> components;
            for (UINT candidate = 0; candidate < kPartitionRegions && region == kPartitionRegions; ++candidate)
            {
                components = PartitionComponents(lattice, owner, candidate);
                if (components.size() > 1)
                {
                    region = candidate;
                }
            }
            if (region == kPartitionRegions)
            {
                return true; // すべて連結
            }
            const vector<UINT>& body = components[0];
            const UINT stray = components[1][0];
            UINT receiver = kPartitionRegions;
            for (UINT next : lattice.Neighbors[stray])
            {
                if (owner[next] != region)
                {
                    receiver = owner[next];
                    break;
                }
            }
            if (receiver == kPartitionRegions)
            {
                return false;
            }
            owner[stray] = receiver;

            XMFLOAT2 bodyCenter{};
            const float bodyWeight = 1.0f / static_cast<float>(body.size());
            for (UINT face : body)
            {
                bodyCenter.x += lattice.Centroids[face].x * bodyWeight;
                bodyCenter.y += lattice.Centroids[face].y * bodyWeight;
            }
            vector<uint8_t> inBody(kPartitionFaces, 0);
            for (UINT face : body)
            {
                inBody[face] = 1;
            }
            UINT best = kPartitionFaces;
            float bestDistance = FLT_MAX;
            for (UINT face = 0; face < kPartitionFaces; ++face)
            {
                if (owner[face] != receiver || face == stray)
                {
                    continue;
                }
                const auto& next = lattice.Neighbors[face];
                if (std::none_of(next.begin(), next.end(), [&](UINT n) { return inBody[n] != 0; }))
                {
                    continue;
                }
                owner[face] = region;
                const bool receiverConnected = PartitionComponents(lattice, owner, receiver).size() == 1;
                owner[face] = receiver;
                const float dx = lattice.Centroids[face].x - bodyCenter.x;
                const float dy = lattice.Centroids[face].y - bodyCenter.y;
                if (receiverConnected && dx * dx + dy * dy < bestDistance)
                {
                    bestDistance = dx * dx + dy * dy;
                    best = face;
                }
            }
            if (best == kPartitionFaces)
            {
                return false;
            }
            owner[best] = region;
        }
        return false;
    }

    uint64_t PartitionRandom(uint64_t& state)
    {
        // splitmix64
        state += 0x9E3779B97F4A7C15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    // 1 枚の表（スロット → 三角形番号）を作る。失敗（数や連結性が崩れた）なら false
    bool BuildPartitionTable(const PartitionLattice& lattice, uint64_t seed, vector<UINT>& slotToFace)
    {
        // 母点：三角形の内側に一様乱数で置く（規則的な初期配置にしないことで、形が揃わない）
        vector<XMFLOAT2> sites;
        while (sites.size() < kPartitionRegions)
        {
            const double x = double(PartitionRandom(seed) >> 11) / double(1ull << 53) * kPartitionGrid;
            const double y = double(PartitionRandom(seed) >> 11) / double(1ull << 53) * kPartitionGrid;
            if (x + y < kPartitionGrid)
            {
                sites.push_back({static_cast<float>(x), static_cast<float>(y)});
            }
        }
        // 各領域の数は最初から 64 にしておき、以降は 2 つの領域の間で三角形を交換するだけにする（数は変わらない）
        vector<UINT> owner(kPartitionFaces);
        for (UINT face = 0; face < kPartitionFaces; ++face)
        {
            owner[face] = face / kPartitionRegionFaces;
        }
        const auto distance = [&](UINT face, UINT region) {
            const float dx = lattice.Centroids[face].x - sites[region].x;
            const float dy = lattice.Centroids[face].y - sites[region].y;
            return dx * dx + dy * dy;
        };
        vector<pair<float, UINT>> gainsA, gainsB;
        for (UINT iteration = 0; iteration < kPartitionIterations; ++iteration)
        {
            // CCVT の交換：領域 a の三角形 f と b の三角形 g を入れ替えると、距離の合計が
            // (d(f,a) - d(f,b)) + (d(g,b) - d(g,a)) だけ減る。減る組がなくなるまで、利得の大きい順に交換する
            bool swapped = true;
            for (UINT pass = 0; swapped && pass < 256; ++pass)
            {
                swapped = false;
                for (UINT a = 0; a < kPartitionRegions; ++a)
                {
                    for (UINT b = a + 1; b < kPartitionRegions; ++b)
                    {
                        gainsA.clear();
                        gainsB.clear();
                        for (UINT face = 0; face < kPartitionFaces; ++face)
                        {
                            if (owner[face] == a)
                            {
                                gainsA.push_back({distance(face, a) - distance(face, b), face});
                            }
                            else if (owner[face] == b)
                            {
                                gainsB.push_back({distance(face, b) - distance(face, a), face});
                            }
                        }
                        std::sort(gainsA.begin(), gainsA.end(), std::greater<>());
                        std::sort(gainsB.begin(), gainsB.end(), std::greater<>());
                        for (size_t k = 0; k < gainsA.size() && k < gainsB.size() &&
                                           gainsA[k].first + gainsB[k].first > 1e-5f; ++k)
                        {
                            owner[gainsA[k].second] = b;
                            owner[gainsB[k].second] = a;
                            swapped = true;
                        }
                    }
                }
            }
            // 母点を領域の重心へ（Lloyd 反復）
            vector<XMFLOAT2> sums(kPartitionRegions, XMFLOAT2{});
            for (UINT face = 0; face < kPartitionFaces; ++face)
            {
                sums[owner[face]].x += lattice.Centroids[face].x;
                sums[owner[face]].y += lattice.Centroids[face].y;
            }
            for (UINT region = 0; region < kPartitionRegions; ++region)
            {
                sites[region] = {sums[region].x / kPartitionRegionFaces, sums[region].y / kPartitionRegionFaces};
            }
        }
        if (!RepairPartition(lattice, owner))
        {
            return false;
        }
        slotToFace.clear();
        slotToFace.reserve(kPartitionFaces);
        for (UINT region = 0; region < kPartitionRegions; ++region)
        {
            const size_t first = slotToFace.size();
            for (UINT face = 0; face < kPartitionFaces; ++face)
            {
                if (owner[face] == region)
                {
                    slotToFace.push_back(face);
                }
            }
            if (slotToFace.size() - first != kPartitionRegionFaces)
            {
                return false;
            }
        }
        return true;
    }

    // 表を作って GPU（アップロードヒープ。読むのは変形 CS だけ）に置く。失敗したら従来の 8×8 の並びのまま
    void CreateMeshletPartition(ID3D12Device* device)
    {
        const PartitionLattice lattice = BuildPartitionLattice();
        vector<UINT> tables;
        tables.reserve(size_t(kPartitionTables) * kPartitionFaces);
        vector<UINT> table;
        for (UINT index = 0; index < kPartitionTables; ++index)
        {
            if (!BuildPartitionTable(lattice, 0x6D65736864657631ull + index * 0x1000193ull, table))
            {
                Debug::Log("Vertex deformation: meshlet partition table %u failed; using 8x8 patches\n", index);
                return;
            }
            tables.insert(tables.end(), table.begin(), table.end());
        }
        const UINT64 bytes = tables.size() * sizeof(UINT);
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        ComPtr<ID3D12Resource> buffer;
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&buffer))) ||
            FAILED(buffer->Map(0, &noRead, &mapped)))
        {
            return;
        }
        memcpy(mapped, tables.data(), bytes);
        buffer->Unmap(0, nullptr);
        buffer->SetName(L"Procedural Meshlet Partition");
        g_MeshletPartition = std::move(buffer);
    }

    bool Initialize()
    {
        if (g_Pipeline)
        {
            return true;
        }
        ID3D12Device* device = GraphicsDevice::GetDevice();
        if (!device)
        {
            return false;
        }
        CD3DX12_DESCRIPTOR_RANGE textureRange;
        textureRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);
        // 6：マテリアルのテクスチャ表（t0, space1。リアルタイム計算の式のプログラムと、式が読むテクスチャ）
        CD3DX12_DESCRIPTOR_RANGE materialRange;
        materialRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 512, 0, 1);
        CD3DX12_ROOT_PARAMETER parameters[8];
        parameters[0].InitAsShaderResourceView(0);
        parameters[1].InitAsUnorderedAccessView(0);
        parameters[2].InitAsUnorderedAccessView(1);
        parameters[3].InitAsConstantBufferView(0);
        parameters[4].InitAsDescriptorTable(1, &textureRange);
        parameters[5].InitAsShaderResourceView(2); // メッシュレット分割の表（CreateMeshletPartition）
        parameters[6].InitAsDescriptorTable(1, &materialRange);
        parameters[7].InitAsUnorderedAccessView(2); // 高さの格子（リアルタイム計算）
        const CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
        const CD3DX12_ROOT_SIGNATURE_DESC description(8, parameters, 1, &sampler);
        ComPtr<ID3DBlob> serialized, errors;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
            FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                               IID_PPV_ARGS(&g_Root))))
        {
            return false;
        }
        ComPtr<ID3DBlob> shader;
        if (FAILED(D3DCompileFromFile(L"shader/hlsl/VertexDeformationCS.hlsl", nullptr,
                                      D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_6_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors)))
        {
            if (errors)
            {
                Debug::Log("Vertex deformation: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
            }
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = g_Root.Get();
        pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&g_Pipeline))))
        {
            return false;
        }
        shader.Reset();
        errors.Reset();
        if (SUCCEEDED(D3DCompileFromFile(L"shader/hlsl/VertexDeformationCS.hlsl", nullptr,
                                       D3D_COMPILE_STANDARD_FILE_INCLUDE, "BuildMeshletBounds", "cs_6_0",
                                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors)))
        {
            pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
            device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&g_MeshletBoundsPipeline));
        }
        CreateMeshletPartition(device);
        // リアルタイム計算のパイプライン。作れなくても通常の変形は使える（その場合は高さマップで描く）
        const D3D_SHADER_MACRO realtimeDefines[] = {{"DEFORMATION_REALTIME", "1"}, {nullptr, nullptr}};
        const auto compileRealtime = [&](const char* entry, ComPtr<ID3D12PipelineState>& target) {
            ComPtr<ID3DBlob> blob, messages;
            if (FAILED(D3DCompileFromFile(L"shader/hlsl/VertexDeformationCS.hlsl", realtimeDefines,
                                          D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, "cs_6_0",
                                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &messages)))
            {
                Debug::Log("Vertex deformation (realtime %s): %s\n", entry,
                           messages ? static_cast<const char*>(messages->GetBufferPointer()) : "compile failed");
                return;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC realtime{};
            realtime.pRootSignature = g_Root.Get();
            realtime.CS = CD3DX12_SHADER_BYTECODE(blob.Get());
            device->CreateComputePipelineState(&realtime, IID_PPV_ARGS(&target));
        };
        compileRealtime("main", g_RealtimePipeline);
        compileRealtime("BuildHeightLattice", g_LatticePipeline);
        return true;
    }

    D3D12_GPU_VIRTUAL_ADDRESS WriteConstants(const void* data, size_t size)
    {
        auto& ring = g_ConstantRings[g_FrameIndex];
        const UINT page = ring.Cursor / kConstantPageEntries;
        if (page >= ring.Pages.size())
        {
            const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(UINT64(kConstantPageEntries) * kConstantSize);
            ComPtr<ID3D12Resource> resource;
            void* mapped = nullptr;
            const CD3DX12_RANGE noRead(0, 0);
            if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE,
                    &description, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&resource))) ||
                FAILED(resource->Map(0, &noRead, &mapped)))
            {
                return 0;
            }
            resource->SetName(L"Procedural Constant Ring");
            ring.Pages.push_back(resource);
            ring.Mapped.push_back(static_cast<UINT8*>(mapped));
        }
        const UINT entry = ring.Cursor % kConstantPageEntries;
        memcpy(ring.Mapped[page] + UINT64(entry) * kConstantSize, data, size);
        ++ring.Cursor;
        return ring.Pages[page]->GetGPUVirtualAddress() + UINT64(entry) * kConstantSize;
    }

    bool AcquirePoolSlot(FrameGeometry& geometry, EntityID owner, ID3D12Resource* base,
                         const D3D12_VERTEX_BUFFER_VIEW& view, UINT meshlets, UINT capacity)
    {
        auto& pages = g_TilePools[{owner, meshlets}];
        shared_ptr<TilePool> pool;
        UINT index = 0;
        for (const auto& page : pages)
        {
            const auto vacant = std::find(page->Used.begin(), page->Used.end(), uint8_t(0));
            if (vacant != page->Used.end())
            {
                pool = page;
                index = static_cast<UINT>(vacant - page->Used.begin());
                break;
            }
        }
        if (!pool)
        {
            pool = make_shared<TilePool>();
            pool->SlotMeshlets = meshlets;
            const UINT64 slotSize = UINT64(meshlets) * kMeshletVertices * sizeof(Vertex);
            const UINT fit = static_cast<UINT>((std::max)(UINT64(1), (UINT64(64) << 20) / (std::max)(slotSize, UINT64(1))));
            pool->Capacity = std::clamp((std::min)(fit, capacity), 1u, 64u);
            pool->Used.assign(pool->Capacity, 0);
            const UINT64 slotBytes = UINT64(meshlets) * kMeshletVertices * sizeof(Vertex);
            const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto vertices = CD3DX12_RESOURCE_DESC::Buffer(slotBytes * pool->Capacity,
                                                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            const auto bounds = CD3DX12_RESOURCE_DESC::Buffer(UINT64(meshlets) * kBoundsStride * pool->Capacity,
                                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            auto* device = GraphicsDevice::GetDevice();
            if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vertices,
                    D3D12FixBufferState(&defaultHeap, &vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER), nullptr, IID_PPV_ARGS(&pool->Vertices))) ||
                FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bounds,
                    D3D12FixBufferState(&defaultHeap, &bounds, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr, IID_PPV_ARGS(&pool->Bounds))))
            {
                return false;
            }
            pool->Vertices->SetName(L"Procedural Plane Tile Pool");
            pool->Bounds->SetName(L"Procedural Plane Tile Pool Bounds");
            pages.push_back(pool);
        }
        pool->Used[index] = 1;
        auto slot = make_shared<PoolSlot>();
        slot->Pool = pool;
        slot->Index = index;
        FrameGeometry created;
        created.Base = base;
        created.View = view;
        created.Current = pool->Vertices;
        created.MeshletBounds = pool->Bounds;
        created.Slot = std::move(slot);
        created.PoolMeshletBase = index * meshlets;
        created.VertexOffset = UINT64(created.PoolMeshletBase) * kMeshletVertices * sizeof(Vertex);
        created.BoundsOffset = UINT64(created.PoolMeshletBase) * kBoundsStride;
        geometry = std::move(created);
        return true;
    }

    // skipPrevious：前フレームの頂点が不要（静的な変位）。Previous バッファを確保せず Current を兼用する
    bool Allocate(FrameGeometry& geometry, ID3D12Resource* base, const D3D12_VERTEX_BUFFER_VIEW& view, bool skipPrevious)
    {
        const bool shared = skipPrevious;
        if (geometry.Base.Get() == base && geometry.View.SizeInBytes == view.SizeInBytes && geometry.Current &&
            (skipPrevious || geometry.Previous))
        {
            return true;
        }
        FrameGeometry created;
        created.Base = base;
        created.View = view;
        const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto vertexDescription =
            CD3DX12_RESOURCE_DESC::Buffer(view.SizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto* device = GraphicsDevice::GetDevice();
        const array<ComPtr<ID3D12Resource>*, 2> outputs = {addressof(created.Current), addressof(created.Previous)};
        for (auto* output : outputs)
        {
            if (shared && output == std::addressof(created.Previous))
            {
                break;
            }
            if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vertexDescription,
                                                       D3D12FixBufferState(&defaultHeap, &vertexDescription, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER), nullptr,
                                                       IID_PPV_ARGS(output->ReleaseAndGetAddressOf()))))
            {
                return false;
            }
        }
        created.Current->SetName(L"Procedural Current Vertices");
        if (created.Previous)
        {
            created.Previous->SetName(L"Procedural Previous Vertices");
        }
        geometry = move(created);
        return true;
    }

    MotionConstants PackMotion(const ProceduralMotionComponent& motion)
    {
        MotionConstants result;
        const double cycles = motion.Time * motion.Speed;
        const float phase = isfinite(cycles) ? static_cast<float>(remainder(cycles, 1.0) * XM_2PI) : 0;
        const float noiseTime = isfinite(cycles) ? static_cast<float>(remainder(cycles, 8192.0)) : 0;
        const auto amplitude = [](float value) {
            return isfinite(value) ? clamp(value, -100.0f, 100.0f) : 0.0f;
        };
        result.AmplitudeAndPhase = {amplitude(motion.Amplitude.x), amplitude(motion.Amplitude.y),
                                    amplitude(motion.Amplitude.z), phase};
        float seedBits;
        memcpy(&seedBits, &motion.Seed, sizeof(seedBits));
        result.Parameters = {isfinite(motion.SpatialFrequency) ? clamp(motion.SpatialFrequency, 0.001f, 4.0f) : 0.3f,
                             noiseTime, static_cast<float>(motion.Method), seedBits};
        return result;
    }

    const MaterialRuntime* DisplacementMaterial(EntityID entity, size_t section)
    {
        if (!ComponentManager::HasComponent<MaterialComponent>(entity) ||
            ComponentManager::HasComponent<TerrainChunkComponent>(entity))
        {
            return nullptr;
        }
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const AssetHandle handle = MaterialManager::Resolve(material, section).RuntimeHandle;
        const auto* runtime = handle ? MaterialManager::FindRuntime(handle) : nullptr;
        if (!runtime || runtime->Editing.DisplacementScale == 0 ||
            (!runtime->Editing.DisplacementMap && !runtime->HasRealtimeDisplacement()))
        {
            return nullptr;
        }
        return runtime;
    }

    // チャンク Plane の高さマップ用 UV オフセット（ワールド連続）。
    //  Plane の UV は u = 0.5 - x / W, v = 0.5 + z / D（CreatePlaneVertices）。
    //  エンティティのローカル空間で見たワールド原点 o を使うと、ローカル点 x の「全体座標」は x - o。
    //  遠景タイル（span 倍に拡大）は u' = span/2 - x/W なので、その差も補正する。
    bool ChunkPlaneUvOffset(EntityID entity, const MeshComponent& ownerMesh, float span, XMFLOAT2& offset)
    {
        if (!ComponentManager::HasComponent<TransformComponent>(entity) || !ownerMesh.HasLocalBounds)
        {
            return false;
        }
        const float width = 2.0f * ownerMesh.LocalBoundsExtents.x;
        const float depth = 2.0f * ownerMesh.LocalBoundsExtents.z;
        if (!(width > 1e-6f) || !(depth > 1e-6f))
        {
            return false;
        }
        XMVECTOR determinant;
        const XMMATRIX inverse = XMMatrixInverse(
            &determinant, TransformMath::World(ComponentManager::GetComponentUnchecked<TransformComponent>(entity)));
        if (!(abs(XMVectorGetX(determinant)) > 1e-12f))
        {
            return false;
        }
        const XMVECTOR origin = XMVector3TransformCoord(XMVectorZero(), inverse);
        const double ox = XMVectorGetX(origin);
        const double oz = XMVectorGetZ(origin);
        const double base = 0.5 - 0.5 * span;
        const double u = base + ox / width;
        const double v = base - oz / depth;
        if (!std::isfinite(u) || !std::isfinite(v))
        {
            return false;
        }
        offset = {static_cast<float>(u), static_cast<float>(v)};
        return true;
    }

    // ---- 変形のディスパッチをフレームの中でまとめて記録する ----
    // チャンク Plane のタイルの読み込み・高さマップのミップ更新では、多数のタイルを同じフレームで作り直す。
    // 以前はタイルごとに「遷移 → 変形 CS → UAV バリア → 境界 CS → 遷移を戻す」を記録しており、共有の
    // 高さマップ・元の頂点・プールのバッファを毎回遷移させるので GPU がタイルごとに直列化していた。
    // ここでは遷移を重複なしで 1 回にまとめ、全タイルの変形 CS → UAV バリア 1 回 → 全タイルの境界 CS → 遷移を戻す
    // の順に記録する（各タイルはプールの別の範囲に書くので、変形 CS どうしの間にバリアは要らない）
    struct PendingDispatch
    {
        D3D12_GPU_VIRTUAL_ADDRESS Base = 0;
        D3D12_GPU_VIRTUAL_ADDRESS Current = 0;
        D3D12_GPU_VIRTUAL_ADDRESS Previous = 0;
        D3D12_GPU_VIRTUAL_ADDRESS Constants = 0;
        D3D12_GPU_VIRTUAL_ADDRESS Bounds = 0; // 0 = 境界を作らない
        UINT Descriptor = 0;
        UINT Groups = 0;
        UINT Meshlets = 0;
        bool Realtime = false;  // リアルタイム計算：先に BuildHeightLattice で格子を作る
        UINT LatticeGroups = 0; // 格子のスレッドグループ数（64 点 / グループ）
    };

    // このフレームのリアルタイム計算に必要な格子のバッファを用意する（足りなければ作り直す）
    bool EnsureLatticeScratch()
    {
        if (g_LatticeCursor <= g_LatticeCapacity && g_LatticeScratch)
        {
            return true;
        }
        const UINT64 capacity = (std::max)(g_LatticeCursor + g_LatticeCursor / 4, UINT64(1) << 20);
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto description =
            CD3DX12_RESOURCE_DESC::Buffer(capacity * sizeof(float), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        ComPtr<ID3D12Resource> buffer;
        if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &description,
                D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                IID_PPV_ARGS(&buffer))))
        {
            return false;
        }
        buffer->SetName(L"Procedural Realtime Height Lattice");
        if (g_LatticeScratch)
        {
            g_RetiredLattice.push_back({g_FlushCount, std::move(g_LatticeScratch)});
        }
        g_LatticeScratch = std::move(buffer);
        g_LatticeCapacity = capacity;
        return true;
    }

    struct PendingTransition
    {
        ID3D12Resource* Resource = nullptr;
        D3D12_RESOURCE_STATES Before = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES After = D3D12_RESOURCE_STATE_COMMON;
    };

    std::vector<PendingDispatch> g_PendingDispatches;
    std::vector<PendingTransition> g_PendingTransitions;      // 変形 CS の前に張り、最後に戻す
    std::vector<PendingTransition> g_PendingBoundsTransitions; // 境界 CS の前に張り、最後に戻す
    std::vector<ID3D12Resource*> g_PendingBoundsUav;           // 境界 CS の前の UAV バリア（変形 CS の書き込み待ち）

    void AddPendingTransition(std::vector<PendingTransition>& list, ID3D12Resource* resource,
                              D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        for (const auto& item : list)
        {
            if (item.Resource == resource)
            {
                return; // 同じリソースは 1 回だけ遷移させる（このフレームのディスパッチはすべて同じ状態で使う）
            }
        }
        list.push_back({resource, before, after});
    }

    void FlushPendingDispatches(ID3D12GraphicsCommandList* commandList)
    {
        if (g_PendingDispatches.empty())
        {
            g_PendingTransitions.clear();
            g_PendingBoundsTransitions.clear();
            g_PendingBoundsUav.clear();
            g_LatticeCursor = 0;
            return;
        }
        RenderProfiler::ScopedEvent profile("Procedural Vertex Dispatches", commandList);
        std::vector<D3D12_RESOURCE_BARRIER> barriers;
        barriers.reserve(g_PendingTransitions.size() + g_PendingBoundsTransitions.size() + g_PendingBoundsUav.size());
        for (const auto& item : g_PendingTransitions)
        {
            barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(item.Resource, item.Before, item.After));
        }
        if (!barriers.empty())
        {
            commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        }
        auto* heap = FrameConstants::GetCbvHeap();
        ID3D12DescriptorHeap* heaps[]{heap};
        commandList->SetDescriptorHeaps(1, heaps);
        commandList->SetComputeRootSignature(g_Root.Get());
        const UINT increment =
            GraphicsDevice::GetDevice()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        // リアルタイム計算の格子。用意できなければ、そのディスパッチは記録しない（前の頂点のまま）
        const bool latticeReady = g_LatticeCursor == 0 || EnsureLatticeScratch();
        const CD3DX12_GPU_DESCRIPTOR_HANDLE materialTable(heap->GetGPUDescriptorHandleForHeapStart(),
                                                          FrameConstants::g_kTEXTURE_SRV_START_INDEX, increment);
        const auto bind = [&](const PendingDispatch& item, D3D12_GPU_VIRTUAL_ADDRESS output) {
            commandList->SetComputeRootShaderResourceView(0, item.Base);
            commandList->SetComputeRootUnorderedAccessView(1, item.Current);
            commandList->SetComputeRootUnorderedAccessView(2, output);
            commandList->SetComputeRootConstantBufferView(3, item.Constants);
            commandList->SetComputeRootDescriptorTable(
                4, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(), item.Descriptor, increment));
            // 表が無いときは CS が読まない（Geometry.z のビット 5 が 0）。ルート引数は未設定にしないよう基本頂点を結ぶ
            commandList->SetComputeRootShaderResourceView(
                5, g_MeshletPartition ? g_MeshletPartition->GetGPUVirtualAddress() : item.Base);
            // 6・7 はリアルタイム計算だけが読む。それ以外でも未設定にしないよう、格子が無ければ出力の頂点を結ぶ
            commandList->SetComputeRootDescriptorTable(6, materialTable);
            commandList->SetComputeRootUnorderedAccessView(
                7, g_LatticeScratch ? g_LatticeScratch->GetGPUVirtualAddress() : item.Current);
        };
        const auto skipped = [&](const PendingDispatch& item) { return item.Realtime && !latticeReady; };
        // 1 段目：リアルタイム計算の格子（式の評価）。各ディスパッチは格子の別の範囲に書くので、間のバリアは要らない
        bool anyLattice = false;
        for (const auto& item : g_PendingDispatches)
        {
            if (!item.Realtime || !item.LatticeGroups || skipped(item))
            {
                continue;
            }
            if (!anyLattice)
            {
                commandList->SetPipelineState(g_LatticePipeline.Get());
                anyLattice = true;
            }
            bind(item, item.Previous);
            commandList->Dispatch((min)(item.LatticeGroups, 65535u), (item.LatticeGroups + 65534u) / 65535u, 1);
        }
        if (anyLattice)
        {
            const auto latticeBarrier = CD3DX12_RESOURCE_BARRIER::UAV(g_LatticeScratch.Get());
            commandList->ResourceBarrier(1, &latticeBarrier);
        }
        // 2 段目：頂点の変形
        bool anyBounds = false;
        ID3D12PipelineState* current = nullptr;
        for (const auto& item : g_PendingDispatches)
        {
            if (skipped(item))
            {
                continue;
            }
            ID3D12PipelineState* pipeline = item.Realtime ? g_RealtimePipeline.Get() : g_Pipeline.Get();
            if (pipeline != current)
            {
                commandList->SetPipelineState(pipeline);
                current = pipeline;
            }
            bind(item, item.Previous);
            commandList->Dispatch((min)(item.Groups, 65535u), (item.Groups + 65534u) / 65535u, 1);
            anyBounds |= item.Bounds != 0;
        }
        barriers.clear();
        if (anyBounds)
        {
            for (ID3D12Resource* resource : g_PendingBoundsUav)
            {
                barriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(resource));
            }
            for (const auto& item : g_PendingBoundsTransitions)
            {
                barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(item.Resource, item.Before, item.After));
            }
            commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            commandList->SetPipelineState(g_MeshletBoundsPipeline.Get());
            const UINT page = MeshDispatch::GroupsPerPage;
            for (const auto& item : g_PendingDispatches)
            {
                if (item.Bounds && !skipped(item))
                {
                    // 境界の出力は u1（ルート 2）
                    bind(item, item.Bounds);
                    commandList->Dispatch((min)(item.Meshlets, page), (item.Meshlets + page - 1) / page, 1);
                }
            }
        }
        barriers.clear();
        for (const auto* list : {&g_PendingTransitions, &g_PendingBoundsTransitions})
        {
            if (list == &g_PendingBoundsTransitions && !anyBounds)
            {
                continue;
            }
            for (const auto& item : *list)
            {
                barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(item.Resource, item.After, item.Before));
            }
        }
        if (!barriers.empty())
        {
            commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        }
        g_PendingDispatches.clear();
        g_PendingTransitions.clear();
        g_PendingBoundsTransitions.clear();
        g_PendingBoundsUav.clear();
        g_LatticeCursor = 0;
        ++g_FlushCount;
        std::erase_if(g_RetiredLattice, [](const auto& entry) { return entry.first + kFrameCount + 1 < g_FlushCount; });
    }

    // triangleList：非インデックスの三角形リスト（プリミティブ）。三角形ごとに細分化し、法線も高さから作り直す。
    // 戻り値：細分化した（grid > 1）か
    bool DispatchGeometry(ID3D12GraphicsCommandList* commandList, const GeometryKey& key, ID3D12Resource* base,
                          const D3D12_VERTEX_BUFFER_VIEW& view, const ProceduralMotionComponent& motion,
                          const MaterialRuntime* displacementRuntime, bool triangleList = false,
                          float averageUvEdge = 0, UINT vertexBudget = kFallbackVertexBudget,
                          UINT planeLod = 0, UINT planeFaceDivisions = 0, bool cacheMeshletBounds = false,
                          bool shareStatic = false, bool coarseRing = false,
                          const XMFLOAT2* worldOffset = nullptr,
                          EntityID poolOwner = g_kINVALID_ENTITY, UINT poolCapacity = 0,
                          UINT maxSubdivision = kMaxSubdivision, XMFLOAT3 planeNormal = {})
    {
        g_PixelDetails.erase(key);
        if (!base || view.StrideInBytes != sizeof(Vertex) || view.SizeInBytes == 0)
        {
            return false;
        }
        auto* heap = FrameConstants::GetCbvHeap();
        if (!heap)
        {
            return false;
        }
        const auto* displacement = displacementRuntime ? &displacementRuntime->Editing : nullptr;
        // リアルタイム計算：高さマップの代わりにグラフの式を格子点ごとに評価する（三角形リストの細分化のみ）
        const int realtimeProgram = displacementRuntime && displacementRuntime->HasRealtimeDisplacement()
            ? displacementRuntime->DisplacementProgramSrv - static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX)
            : -1;
        const bool realtime = triangleList && RealtimePipelinesReady() && realtimeProgram >= 0 && realtimeProgram < 512;
        const int texture = displacementRuntime && !realtime ? displacementRuntime->DisplacementTextureDescriptor : -1;
        UINT residentMip = 0;
        UINT64 textureContentRevision = 0;
        auto heightMap = texture >= 0
            ? TextureManager::GetTextureResource(texture, &residentMip, &textureContentRevision) : nullptr;
        const auto errorMap = TextureManager::GetTextureResource(TextureManager::GetErrorTextureIndex());
        const bool useDisplacement = realtime || (heightMap && heightMap.Get() != errorMap.Get());
        if (realtime)
        {
            // 頂点のキャッシュは、公開済みのプログラム（+ 評価時刻）が変わったときだけ作り直す
            textureContentRevision = displacementRuntime->DisplacementProgramPublishedHash;
        }
        if (!motion.Enabled && !useDisplacement)
        {
            return false;
        }
        // 三角形リストは各三角形を GPU で grid×grid に分割し、面の内側でも高さをサンプルする。
        // 以前は 6 頂点の Plane だけ 8×8 で、分割数を上げた Plane は元の頂点のままだった（ローポリの原因）。
        //  grid = min(テクセル密度に必要な分割, 頂点数の上限から決まる分割)
        const UINT baseVertices = view.SizeInBytes / view.StrideInBytes;
        const bool canSubdivide = useDisplacement && triangleList && baseVertices % 3 == 0;
        UINT grid = 1;
        UINT edgeGrid = 0;
        const bool farTile = planeLod == PlaneChunkComponent::FarLod;
        const float span = farTile ? static_cast<float>(PlaneChunkComponent::FarSpan) : 1.0f;
        if (canSubdivide)
        {
            // 高さマップは、テクセル密度より細かく分割しても形が変わらない。リアルタイム計算は解像度が無いので、
            // 頂点数の上限だけで決める
            UINT texelGrid = maxSubdivision;
            if (!realtime)
            {
                const auto description = heightMap->GetDesc();
                const float texels =
                    averageUvEdge * static_cast<float>((std::max)(description.Width, UINT64(description.Height)));
                texelGrid = texels > 1.0f ? static_cast<UINT>(std::ceil(texels)) : 1u;
            }
            const UINT budgetGrid = static_cast<UINT>(std::floor(std::sqrt(double(vertexBudget) / (std::max)(baseVertices, 1u))));
            grid = std::clamp((std::min)(texelGrid, budgetGrid), 1u, maxSubdivision);
            if (planeFaceDivisions != 0)
            {
                // Every LOD must contain the complete common boundary lattice.
                const UINT powerOfTwo = std::bit_floor(grid);
                const UINT intermediate = powerOfTwo + powerOfTwo / 2;
                // Multiples of eight preserve the same lattice across LODs and 2×2 far tiles.
                grid = maxSubdivision > kMaxSubdivision && powerOfTwo >= 16 && grid >= intermediate
                    ? intermediate : powerOfTwo;
                edgeGrid = planeFaceDivisions * (std::max)(1u, grid >> (coarseRing ? 3 : 2));
                grid = farTile ? (std::max)(PlaneChunkComponent::FarSpan, grid >> 2)
                               : (std::max)(1u, grid >> planeLod);
            }
        }
        if (view.SizeInBytes > UINT_MAX / (grid * grid))
        {
            return false;
        }
        auto outputView = view;
        outputView.SizeInBytes *= grid * grid;
        const bool staticDisplacement = useDisplacement && !motion.Enabled &&
            displacement->DisplacementScroll[0] == 0 && displacement->DisplacementScroll[1] == 0;
        // 生成テクスチャ（内容リビジョンあり）でも静的なら共有する。リビジョンはキャッシュ判定に含める
        const bool shared = shareStatic && staticDisplacement;
        const bool world = useDisplacement && worldOffset != nullptr;
        const XMFLOAT2 tileOffset = world ? *worldOffset : XMFLOAT2{};
        const auto sameOffset = [&](const FrameGeometry& g) {
            return g.StaticWorld == world && g.StaticOffset.x == tileOffset.x && g.StaticOffset.y == tileOffset.y;
        };
        if (useDisplacement && triangleList)
        {
            // ピクセルの細部法線のパラメーター。頂点の UV 間隔は CS の uvStep と同じ（三角形の最長辺 ≒ 平均辺 × 1.24）
            const int heapIndex = texture - static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX);
            const double now = motion.Time;
            const auto scroll = [&](size_t axis) {
                return static_cast<float>(std::remainder(displacement->DisplacementScroll[axis] * now, 1.0));
            };
            const float subdivision = static_cast<float>((std::max)(grid, 1u));
            PixelDetail detail;
            if (heapIndex >= 0 && heapIndex < 512 && averageUvEdge > 0)
            {
                detail.Detail0 = {static_cast<float>(heapIndex), displacement->DisplacementScale,
                                  scroll(0) + tileOffset.x, scroll(1) + tileOffset.y};
                // w = 読み込み済みの最も細かいミップ（ストリーミング中はそれより細かいミップを読まない）
                if (world)
                {
                    detail.Detail1 = {planeNormal.x, planeNormal.y, planeNormal.z, static_cast<float>(residentMip)};
                }
                else
                {
                    detail.Detail1 = {0.0f, 0.5f * 1.243f * averageUvEdge * span / subdivision, 1.0f,
                                      static_cast<float>(residentMip)};
                }
            }
            g_PixelDetails[key] = detail;
        }
        FrameGeometry& slot = g_Frames[g_FrameIndex][key];
        if (shared)
        {
            const auto cached = g_SharedGeometry.find(key);
            if (cached != g_SharedGeometry.end())
            {
                auto& snapshot = cached->second;
                if (snapshot.Base.Get() == base && snapshot.View.SizeInBytes == outputView.SizeInBytes &&
                    snapshot.HeightMap.Get() == heightMap.Get() && snapshot.StaticTexture == texture &&
                    snapshot.StaticScale == displacement->DisplacementScale && snapshot.StaticEdgeGrid == edgeGrid &&
                    snapshot.ResidentMip == residentMip && snapshot.TextureContentRevision == textureContentRevision &&
                    sameOffset(snapshot))
                {
                    snapshot.Revision = g_Revision;
                    slot = snapshot;
                    return grid > 1;
                }
            }
        }
        else if (slot.SharedGeneration)
        {
            slot = {};
        }
        // Each frame slot retains its references until its GPU fence completes.
        FrameGeometry snapshot;
        FrameGeometry& geometry = shared ? snapshot : slot;
        const bool skipPrevious = shared || staticDisplacement;
        const UINT vertexCount = outputView.SizeInBytes / view.StrideInBytes;
        const UINT meshletCount = cacheMeshletBounds && g_MeshletBoundsPipeline
            ? MeshDispatch::MeshletCount(vertexCount) : 0;
        const bool pooled = shared && world && meshletCount && poolOwner != g_kINVALID_ENTITY && poolCapacity;
        if (pooled ? !AcquirePoolSlot(geometry, poolOwner, base, outputView, meshletCount, poolCapacity)
                   : !Allocate(geometry, base, outputView, skipPrevious))
        {
            return false;
        }
        if (meshletCount && !geometry.MeshletBounds)
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto bounds = CD3DX12_RESOURCE_DESC::Buffer(
                UINT64(meshletCount) * 2 * sizeof(XMFLOAT4), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            GraphicsDevice::GetDevice()->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &bounds, D3D12FixBufferState(&heap, &bounds, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                IID_PPV_ARGS(&geometry.MeshletBounds));
        }
        const bool buildBounds = meshletCount && geometry.MeshletBounds;
        if (!shared && staticDisplacement && geometry.StaticTexture == texture && geometry.HeightMap.Get() == heightMap.Get() &&
            geometry.StaticScale == displacement->DisplacementScale && geometry.StaticEdgeGrid == edgeGrid &&
            geometry.ResidentMip == residentMip && geometry.TextureContentRevision == textureContentRevision &&
            sameOffset(geometry) && (!buildBounds || geometry.MeshletBoundsValid))
        {
            geometry.Revision = g_Revision;
            return grid > 1;
        }

        History& history = g_History[key];
        Constants constants;
        constants.Current = motion.Enabled ? PackMotion(motion) : MotionConstants{};
        const bool reset = !history.Valid || history.BaseAddress != view.BufferLocation || motion.Time < history.Time;
        constants.Previous = reset ? constants.Current : history.Motion;
        constants.Geometry = {vertexCount, view.StrideInBytes,
                              (useDisplacement ? 1u : 0u) | (useDisplacement && triangleList ? 2u : 0u) |
                                  (staticDisplacement ? 4u : 0u) | (skipPrevious ? 8u : 0u) | (world ? 16u : 0u) |
                                  (g_MeshletPartition ? 32u : 0u), grid};
        if (useDisplacement)
        {
            const double now = motion.Time;
            const double previous = reset ? now : history.Time;
            const auto offset = [&](size_t axis, double time) {
                return static_cast<float>(std::remainder(displacement->DisplacementScroll[axis] * time, 1.0));
            };
            constants.Displacement = {displacement->DisplacementScale, offset(0, now) + tileOffset.x,
                                      offset(1, now) + tileOffset.y, offset(0, previous) + tileOffset.x};
            constants.DisplacementPrevious.x = offset(1, previous) + tileOffset.y;
            constants.DisplacementPrevious.y = static_cast<float>(edgeGrid);
            constants.DisplacementPrevious.z = span;
        }
        UINT latticeGroups = 0;
        if (realtime)
        {
            // 元の三角形ごとに (grid + 3)² 点の格子（外周 1 点を含む）。このフレームの格子の後ろに割り当てる
            const UINT64 side = UINT64(grid) + 3u;
            const UINT64 points = UINT64(baseVertices / 3u) * side * side;
            if (g_LatticeCursor + points > UINT_MAX || points / 64u + 1u > UINT_MAX)
            {
                return false;
            }
            constants.Realtime = {static_cast<UINT>(realtimeProgram), static_cast<UINT>(g_LatticeCursor),
                                  static_cast<UINT>(side), 0u};
            constants.RealtimeTime.x = displacementRuntime->DisplacementProgramTime;
            g_LatticeCursor += points;
            latticeGroups = static_cast<UINT>((points + 63u) / 64u);
        }
        const D3D12_GPU_VIRTUAL_ADDRESS constantAddress = WriteConstants(&constants, sizeof(constants));
        if (!constantAddress)
        {
            return false;
        }

        D3D12_HEAP_PROPERTIES heapProperties{};
        base->GetHeapProperties(&heapProperties, nullptr);
        const bool uploadBase = heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD;
        // 記録は FlushPendingDispatches がまとめて行う（PrepareFrame の最後。遷移は重複なしで 1 回）
        (void)commandList;
        if (heightMap)
        {
            AddPendingTransition(g_PendingTransitions, heightMap.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (!uploadBase)
        {
            AddPendingTransition(g_PendingTransitions, base, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        AddPendingTransition(g_PendingTransitions, geometry.Current.Get(),
                             D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (geometry.Previous)
        {
            AddPendingTransition(g_PendingTransitions, geometry.Previous.Get(),
                                 D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        PendingDispatch pending;
        pending.Base = view.BufferLocation;
        pending.Current = geometry.Current->GetGPUVirtualAddress() + geometry.VertexOffset;
        pending.Previous = geometry.Previous ? geometry.Previous->GetGPUVirtualAddress() : pending.Current;
        pending.Constants = constantAddress;
        pending.Descriptor = texture >= 0 ? static_cast<UINT>(texture)
                                          : static_cast<UINT>(TextureManager::GetDefaultTextureIndex());
        pending.Groups = (constants.Geometry.x + 63u) / 64u;
        pending.Realtime = realtime;
        pending.LatticeGroups = latticeGroups;
        geometry.MeshletBoundsValid = buildBounds;
        if (buildBounds)
        {
            pending.Bounds = geometry.MeshletBounds->GetGPUVirtualAddress() + geometry.BoundsOffset;
            pending.Meshlets = meshletCount;
            if (std::find(g_PendingBoundsUav.begin(), g_PendingBoundsUav.end(), geometry.Current.Get()) ==
                g_PendingBoundsUav.end())
            {
                g_PendingBoundsUav.push_back(geometry.Current.Get());
            }
            AddPendingTransition(g_PendingBoundsTransitions, geometry.MeshletBounds.Get(),
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        g_PendingDispatches.push_back(pending);
        history ={view.BufferLocation, constants.Current, motion.Time, true};
        geometry.Revision = g_Revision;
        geometry.HeightMap = std::move(heightMap);
        geometry.StaticTexture = staticDisplacement ? texture : -1;
        geometry.StaticScale = staticDisplacement ? displacement->DisplacementScale : 0;
        geometry.StaticEdgeGrid = edgeGrid;
        geometry.StaticOffset = tileOffset;
        geometry.StaticWorld = world;
        geometry.ResidentMip = residentMip;
        geometry.TextureContentRevision = textureContentRevision;
        if (shared)
        {
            geometry.SharedGeneration = ++g_NextSharedGeneration;
            slot = geometry;
            g_SharedGeometry.insert_or_assign(key, std::move(snapshot));
        }
        ++g_Dispatches;
        return grid > 1;
    }

    bool Resolve(const GeometryKey& key, VertexDeformationView& output)
    {
        if (!VertexDeformation::IsRequested(get<0>(key)))
        {
            return false;
        }
        const auto found = g_Frames[g_FrameIndex].find(key);
        if (found == g_Frames[g_FrameIndex].end() || found->second.Revision != g_Revision)
        {
            return false;
        }
        const auto& geometry = found->second;
        output.CurrentResource = geometry.Current.Get();
        output.PreviousResource = geometry.Previous ? geometry.Previous.Get() : geometry.Current.Get();
        output.MeshletBounds = geometry.MeshletBoundsValid
            ? geometry.MeshletBounds->GetGPUVirtualAddress() + geometry.BoundsOffset : 0;
        output.CurrentView = geometry.View;
        output.PreviousView = geometry.View;
        output.CurrentView.BufferLocation = geometry.Current->GetGPUVirtualAddress() + geometry.VertexOffset;
        output.PreviousView.BufferLocation = geometry.Previous
            ? geometry.Previous->GetGPUVirtualAddress() : output.CurrentView.BufferLocation;
        output.PoolVertices = 0;
        output.PoolBounds = 0;
        output.PoolMeshletBase = 0;
        if (geometry.Slot && geometry.MeshletBoundsValid)
        {
            output.PoolVertices = geometry.Current->GetGPUVirtualAddress();
            output.PoolBounds = geometry.MeshletBounds->GetGPUVirtualAddress();
            output.PoolMeshletBase = geometry.PoolMeshletBase;
        }
        output.GeometryRevision = geometry.Revision;
        output.SharedGeneration = geometry.SharedGeneration;
        return true;
    }
}

bool VertexDeformation::PreparePipeline()
{
    return Initialize();
}

bool VertexDeformation::CanTileDisplacedPlane(EntityID entity)
{
    if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        if (motion.Enabled && motion.Target == Procedural::MotionTarget::MeshVertices)
        {
            return false;
        }
    }
    const auto* material = DisplacementMaterial(entity, 0);
    if (!g_Pipeline || !material || material->DisplacementTextureDescriptor < 0)
    {
        return false;
    }
    const auto texture = TextureManager::GetTextureResource(material->DisplacementTextureDescriptor);
    return texture && texture.Get() != TextureManager::GetTextureResource(TextureManager::GetErrorTextureIndex()).Get();
}

bool VertexDeformation::HasDisplacedPlane()
{
    return g_HasDisplacedPlane;
}

bool VertexDeformation::GetChunkPlaneUvOffset(EntityID entity, XMFLOAT2& offset)
{
    if (!IsRequested(entity))
    {
        return false;
    }
    EntityID owner = entity;
    float span = 1.0f;
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        const auto& chunk = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity);
        owner = chunk.MeshSource;
        span = chunk.PlaneLod == PlaneChunkComponent::FarLod ? static_cast<float>(PlaneChunkComponent::FarSpan) : 1.0f;
    }
    if (owner == g_kINVALID_ENTITY || !ProceduralScene::GetActivePlaneChunks(owner) ||
        !ComponentManager::HasComponent<MeshComponent>(owner))
    {
        return false;
    }
    const auto& ownerMesh = ComponentManager::GetComponentUnchecked<MeshComponent>(owner);
    if (ownerMesh.PrimitiveType != static_cast<int>(ObjectType::PLANE))
    {
        return false;
    }
    // ワールド連続の高さは、動かない変位だけ（動く変位は従来どおりタイルごとの頂点で描く）
    if (ComponentManager::HasComponent<ProceduralMotionComponent>(owner) &&
        ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(owner).Enabled)
    {
        return false;
    }
    return ChunkPlaneUvOffset(entity, ownerMesh, span, offset);
}

bool VertexDeformation::UsesRealtimeDisplacement(EntityID entity)
{
    if (!Registry::IsAlive(entity) || !RealtimePipelinesReady())
    {
        return false;
    }
    // チャンク Plane のタイルは、元の Plane のマテリアルで決まる
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        entity = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity).MeshSource;
        if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity))
        {
            return false;
        }
    }
    const auto* runtime = DisplacementMaterial(entity, 0);
    return runtime && runtime->HasRealtimeDisplacement();
}

bool VertexDeformation::IsRequested(EntityID entity)
{
    if (!Registry::IsAlive(entity) || ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        return false;
    }
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        const auto source = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity).MeshSource;
        return source != g_kINVALID_ENTITY && Registry::IsAlive(source) &&
               ComponentManager::HasComponent<PlaneChunkComponent>(source) && IsRequested(source);
    }
    if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        if (motion.Enabled && motion.Target == Procedural::MotionTarget::MeshVertices)
        {
            return true;
        }
    }
    if (DisplacementMaterial(entity, 0))
    {
        return true;
    }
    if (ComponentManager::HasComponent<StaticModelComponent>(entity) &&
        ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        const auto& slots = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).MaterialSlots;
        for (size_t i = 1; i < slots.size(); ++i)
        {
            if (DisplacementMaterial(entity, i))
            {
                return true;
            }
        }
    }
    return false;
}

void VertexDeformation::PrepareFrame(ID3D12GraphicsCommandList* commandList, UINT frameIndex)
{
    g_FrameIndex = frameIndex % kFrameCount;
    g_ConstantRings[g_FrameIndex].Cursor = 0; // このスロットのフェンスは完了済み
    g_Dispatches = 0;
    ++g_Revision;
    if (!commandList || !Initialize())
    {
        return;
    }
    RenderProfiler::ScopedEvent profile("Procedural Vertices", commandList);
    set<GeometryKey> live;
    set<EntityID> candidates;
    map<EntityID, unsigned> planeLods;
    map<EntityID, vector<EntityID>> planeTiles;
    bool hasDisplacedPlane = false;
    for (EntityID tile : World::GetView<TerrainChunkComponent>())
    {
        const auto& chunk = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(tile);
        if (chunk.MeshSource != g_kINVALID_ENTITY)
        {
            planeLods[chunk.MeshSource] |= 1u << chunk.PlaneLod;
            planeTiles[chunk.MeshSource].push_back(tile);
        }
    }
    for (EntityID entity : World::GetView<ProceduralMotionComponent>())
    {
        candidates.insert(entity);
    }
    for (EntityID entity : World::GetView<MaterialComponent>())
    {
        if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
        {
            continue;
        }
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        if (material.RuntimeHandle || !material.MaterialSlots.empty())
        {
            candidates.insert(entity);
        }
    }
    for (EntityID entity : candidates)
    {
        if (!IsRequested(entity))
        {
            continue;
        }
        ProceduralMotionComponent motion{};
        motion.Enabled = false;
        motion.Time = MaterialManager::GraphTime();
        if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
        {
            const auto& configured = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
            if (configured.Enabled && configured.Target == Procedural::MotionTarget::MeshVertices)
            {
                motion = configured;
            }
        }
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            const auto& modelComponent = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
            const auto* model = ModelManager::GetStaticModel(modelComponent.ModelId);
            if (!model)
            {
                continue;
            }
            for (UINT meshIndex = 0; meshIndex < model->GetMeshCount(); ++meshIndex)
            {
                const auto& mesh = model->GetMeshData(meshIndex);
                const auto* displacement = DisplacementMaterial(entity, meshIndex);
                if (!motion.Enabled && !displacement)
                {
                    continue;
                }
                GeometryKey key(entity, meshIndex, -1);
                live.insert(key);
                DispatchGeometry(commandList, key, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion, displacement);
                for (int outlineMode = 0; outlineMode < kToonOutlineModeCount; ++outlineMode)
                {
                    if (!mesh.TeoVertexBuffers[outlineMode])
                    {
                        continue;
                    }
                    key = {entity, meshIndex, outlineMode};
                    live.insert(key);
                    DispatchGeometry(commandList, key, mesh.TeoVertexBuffers[outlineMode].Get(),
                                     mesh.TeoVertexBufferViews[outlineMode], motion, displacement);
                }
            }
        }
        else if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
            const GeometryKey key(entity, kPrimitiveMesh, -1);
            live.insert(key);
            const auto* displacement = DisplacementMaterial(entity, 0);
            // Nanite で描けるものはメッシュシェーダーが画面に合わせて細分化する。ここでの細分化は影 / レイトレーシング用
            const bool native = displacement && GPUDrivenRenderer::CanDrawNativeDisplacement(entity);
            const auto lods = planeLods.find(entity);
            // Nanite で描けるチャンク Plane も、影 / レイトレーシングはタイルごとの頂点を使うので作り続ける
            // （画面はメッシュシェーダーが画面サイズでテッセレーションし、高さは同じ式なので形は揃う）
            const bool chunkedPlane = lods != planeLods.end() &&
                mesh.PrimitiveType == static_cast<int>(ObjectType::PLANE);
            const auto* chunks = chunkedPlane ? ProceduralScene::GetActivePlaneChunks(entity) : nullptr;
            const bool coarseRing = chunkedPlane && (lods->second & (1u << PlaneChunkComponent::FarLod));
            const bool cacheBounds = chunkedPlane && MeshShaderPipeline::IsAvailable();
            const bool stitchPlane = chunks && !motion.Enabled && (chunks->AutoLod || coarseRing);
            const UINT faceDivisions = stitchPlane ? std::clamp(mesh.PrimitiveFaceDivisions, 1, 16) : 0;
            float averageUvEdge = AverageUvEdge(mesh.NaniteMesh.get());
            if (mesh.PrimitiveType == static_cast<int>(ObjectType::PLANE))
            {
                const bool naniteMeshSubdivided =
                    mesh.NaniteMesh != nullptr && mesh.NaniteMesh->VertexCount != mesh.VertexCount;
                if (chunkedPlane || naniteMeshSubdivided || averageUvEdge <= 0.0f)
                {
                    const int baseDivisions = std::clamp(mesh.PrimitiveFaceDivisions, 1, 16);
                    averageUvEdge = (2.0f + std::sqrt(2.0f)) / (3.0f * static_cast<float>(baseDivisions));
                }
            }
            // チャンク Plane はタイル（と Plane 自身）ごとにワールド位置から UV オフセットを求め、
            // 高さマップをワールド連続でサンプルする。
            const bool worldContinuous = chunkedPlane && displacement != nullptr && !motion.Enabled;
            XMFLOAT2 ownerOffset{};
            const bool ownerWorld = worldContinuous && ChunkPlaneUvOffset(entity, mesh, 1.0f, ownerOffset);
            const auto tileList = planeTiles.find(entity);
            const int radius = chunks ? std::clamp(chunks->Radius, 1, 3) : 1;
            const size_t tileCount = static_cast<size_t>(2 * radius + 1) * (2 * radius + 1);
            // 静的な変位（動かない）は共有キャッシュに 1 つだけ持つので、頂点を多く使える
            const bool staticPlane = displacement != nullptr && !motion.Enabled &&
                displacement->Editing.DisplacementScroll[0] == 0 && displacement->Editing.DisplacementScroll[1] == 0;
            // 自動 LOD：LOD0 は最大 4×4（ヒステリシス込み）、LOD1 は 5×5 の外周まで（頂点 1/4）、残りは 1/16
            const bool autoLod = chunks && chunks->AutoLod;
            const double weightedTiles = autoLod
                ? (std::min)(tileCount, size_t(16)) +
                      (tileCount > 16 ? double((std::min)(tileCount, size_t(25)) - 16) / 4.0 : 0.0) +
                      (tileCount > 25 ? double(tileCount - 25) / 16.0 : 0.0)
                : double(tileCount);
            // 全タイルで同じ上限にする（境界の格子 edgeGrid が一致しないと継ぎ目ができるため）
            //  自動 LOD オフ：全タイルがチャンクなしの Plane と同じ上限（= 同じ細分化）。
            //    以前は合計の上限をタイル数で割っていたため、面の分割数が 2 以上だと 1 タイルが粗くなっていた。
            //    VRAM はタイル数 × 1 枚分（半径 1 で約 9 倍）。
            //  自動 LOD オン：遠いタイルの分を近いタイルに回す（合計の上限を重み付きのタイル数で割る）
            const UINT planeBudget = staticPlane ? kStaticVertexBudget : kFallbackVertexBudget;
            const UINT baseTileBudget = worldContinuous && autoLod
                ? std::clamp(static_cast<UINT>(kChunkTotalVertexBudget / (std::max)(weightedTiles, 1.0)),
                             kChunkMinVertexBudget, planeBudget)
                : planeBudget;
            const UINT budgetMultiplier = chunks && ownerWorld && staticPlane
                ? static_cast<UINT>(std::clamp(chunks->VertexBudgetMultiplier, 1,
                                              PlaneChunkComponent::MaxVertexBudgetMultiplier)) : 1u;
            const UINT maxSubdivision = budgetMultiplier > 1 ? kMaxChunkSubdivision : kMaxSubdivision;
            const UINT neighborhoodBudget = static_cast<UINT>(kChunkTotalVertexBudget * budgetMultiplier / weightedTiles);
            const UINT tileBudget = (std::max)(baseTileBudget, (std::min)(baseTileBudget * budgetMultiplier,
                                                                       neighborhoodBudget));
            XMFLOAT3 planeNormal{};
            if (chunks && ownerWorld)
            {
                planeNormal = {2.0f * mesh.LocalBoundsExtents.x, 2.0f * mesh.LocalBoundsExtents.z,
                               std::clamp(chunks->PixelNormalStrength, 0.0f, 1.0f)};
            }
            // Nanite で描く近いチャンク Plane の頂点変形は影 / DXR BLAS 用に限定し、VRAM と BLAS 再構築負荷を抑える。
            // 遠景タイル（FarLod）と非 Nanite 経路は従来どおり tileBudget を使う。
            const UINT ownerVertexBudget = native ? (chunkedPlane ? kNativeChunkVertexBudget : kNativeVertexBudget) : tileBudget;
            const UINT ownerMaxSubdivision =
                (native && chunkedPlane) ? kMaxNativeChunkSubdivision : maxSubdivision;
            const bool subdivided =
                DispatchGeometry(commandList, key, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion, displacement,
                                 true, averageUvEdge, ownerVertexBudget, 0,
                                 faceDivisions, cacheBounds, chunkedPlane, coarseRing,
                                 ownerWorld ? &ownerOffset : nullptr, entity, static_cast<UINT>(tileCount),
                                 ownerMaxSubdivision, planeNormal);
            hasDisplacedPlane |= displacement != nullptr && subdivided && !native;
            if (worldContinuous)
            {
                if (tileList != planeTiles.end())
                {
                    for (EntityID tile : tileList->second)
                    {
                        const unsigned lod =
                            ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(tile).PlaneLod;
                        const bool isFarTile = lod == PlaneChunkComponent::FarLod;
                        const float span = isFarTile ? static_cast<float>(PlaneChunkComponent::FarSpan) : 1.0f;
                        XMFLOAT2 tileOffset{};
                        if (!ChunkPlaneUvOffset(tile, mesh, span, tileOffset))
                        {
                            continue;
                        }
                        const GeometryKey tileKey(tile, kPrimitiveMesh, -1);
                        live.insert(tileKey);
                        const bool useNativeNearBudget = native && !isFarTile;
                        const UINT perTileBudget = useNativeNearBudget ? kNativeChunkVertexBudget : tileBudget;
                        const UINT perTileMaxSubdivision =
                            useNativeNearBudget ? kMaxNativeChunkSubdivision : maxSubdivision;
                        const unsigned effectiveLod = stitchPlane ? lod : (isFarTile ? lod : 0u);
                        DispatchGeometry(commandList, tileKey, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion,
                                         displacement, true, averageUvEdge, perTileBudget,
                                         effectiveLod,
                                         faceDivisions, cacheBounds, chunkedPlane, coarseRing, &tileOffset,
                                         entity, static_cast<UINT>(tileCount), perTileMaxSubdivision, planeNormal);
                    }
                }
            }
            else if (stitchPlane && (subdivided || coarseRing))
            {
                for (unsigned lod = 1; lod <= PlaneChunkComponent::FarLod; ++lod)
                {
                    if (lods->second & (1u << lod))
                    {
                        const GeometryKey lodKey(entity, kPrimitiveMesh, static_cast<int>(lod));
                        live.insert(lodKey);
                        DispatchGeometry(commandList, lodKey, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion,
                                         displacement, true, averageUvEdge, tileBudget, lod, faceDivisions,
                                         cacheBounds, chunkedPlane, coarseRing);
                    }
                }
            }
        }
    }
    // このフレームに作り直したタイル・メッシュの変形をまとめて記録する
    FlushPendingDispatches(commandList);
    // Nanite で描けるかが変わったエンティティは GPU シーンの対応可否（SupportsEntity）を判定し直す
    for (EntityID entity : candidates)
    {
        const bool requested = IsRequested(entity);
        const bool native = requested && GPUDrivenRenderer::CanDrawNativeDisplacement(entity);
        const auto found = g_NativeDisplacement.find(entity);
        if (!requested)
        {
            if (found != g_NativeDisplacement.end())
            {
                g_NativeDisplacement.erase(found);
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
            }
            continue;
        }
        if (found == g_NativeDisplacement.end() || found->second != native)
        {
            g_NativeDisplacement[entity] = native;
            GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
            // チャンク Plane のタイルも、Nanite で描けるかが変わる（所有者と同じ判定）
            if (const auto tiles = planeTiles.find(entity); tiles != planeTiles.end())
            {
                for (const EntityID tile : tiles->second)
                {
                    GpuSceneChanges::Notify(tile, GpuSceneDirtyFlags::Material);
                }
            }
        }
    }
    for (auto it = g_NativeDisplacement.begin(); it != g_NativeDisplacement.end();)
    {
        it = candidates.count(it->first) ? next(it) : g_NativeDisplacement.erase(it);
    }
    if (hasDisplacedPlane != g_HasDisplacedPlane)
    {
        g_HasDisplacedPlane = hasDisplacedPlane;
        for (EntityID entity : World::GetView<MaterialComponent>())
        {
            if (IsRequested(entity))
            {
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
            }
        }
    }
    // フェンスが完了したのは現在のフレームスロットだけ。他のスロットは安全になるまで旧バッファを保持する。
    std::erase_if(g_SharedGeometry, [](const auto& entry) { return entry.second.Revision != g_Revision; });
    for (auto it = g_Frames[g_FrameIndex].begin(); it != g_Frames[g_FrameIndex].end();)
    {
        if (!live.count(it->first))
        {
            it = g_Frames[g_FrameIndex].erase(it);
        }
        else
        {
            ++it;
        }
    }
    std::erase_if(g_PixelDetails, [&](const auto& entry) { return !live.count(entry.first); });
    for (auto it = g_TilePools.begin(); it != g_TilePools.end();)
    {
        std::erase_if(it->second, [](const shared_ptr<TilePool>& page) {
            return page.use_count() == 1 && std::find(page->Used.begin(), page->Used.end(), uint8_t(1)) == page->Used.end();
        });
        it = it->second.empty() ? g_TilePools.erase(it) : next(it);
    }
    for (auto it = g_History.begin(); it != g_History.end();)
    {
        if (!live.count(it->first))
        {
            it = g_History.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

bool VertexDeformation::TryResolveMesh(EntityID entity, VertexDeformationView& output)
{
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        const auto& chunk = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity);
        const auto source = chunk.MeshSource;
        if (source != g_kINVALID_ENTITY && Registry::IsAlive(source) &&
            ComponentManager::HasComponent<PlaneChunkComponent>(source))
        {
            // ワールド連続の変位では、タイルごとに専用のジオメトリがある
            if (Resolve({entity, kPrimitiveMesh, -1}, output))
            {
                return true;
            }
            if (chunk.PlaneLod != 0 && Resolve({source, kPrimitiveMesh, static_cast<int>(chunk.PlaneLod)}, output))
            {
                return true;
            }
            entity = source;
        }
    }
    return Resolve({entity, kPrimitiveMesh, -1}, output);
}

bool VertexDeformation::TryResolveStaticMesh(EntityID entity, UINT meshIndex, VertexDeformationView& output,
                                             int outlineMode)
{
    return Resolve({entity, meshIndex, outlineMode}, output);
}

bool VertexDeformation::TryGetLocalBounds(EntityID entity, XMFLOAT3& center, XMFLOAT3& extents)
{
    const EntityID boundsEntity = entity;
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        const auto source = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity).MeshSource;
        if (source != g_kINVALID_ENTITY && Registry::IsAlive(source) &&
            ComponentManager::HasComponent<PlaneChunkComponent>(source))
        {
            entity = source;
        }
    }
    if (!IsRequested(entity))
    {
        return false;
    }
    bool isPlanePrimitive = false;
    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto* model =
            ModelManager::GetStaticModel(ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId);
        if (!model)
        {
            return false;
        }
        center = model->GetAabbCenter();
        extents = model->GetAabbExtents();
    }
    else if (ComponentManager::HasComponent<MeshComponent>(entity))
    {
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(boundsEntity);
        if (!mesh.HasLocalBounds)
        {
            return false;
        }
        center = mesh.LocalBoundsCenter;
        extents = mesh.LocalBoundsExtents;
        const auto& sourceMesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        isPlanePrimitive = sourceMesh.PrimitiveType == static_cast<int>(ObjectType::PLANE);
    }
    else
    {
        return false;
    }

    float maxAbsDisplacement = 0.0f;
    float minSignedHeight = 0.0f;
    float maxSignedHeight = 0.0f;
    const auto accumulateDisplacementScale = [&](float scale) {
        if (!std::isfinite(scale) || scale == 0.0f)
        {
            return;
        }
        maxAbsDisplacement = (std::max)(maxAbsDisplacement, std::abs(scale));
        const float hexLow = scale * kHexDisplacementMinFactor;
        const float hexHigh = scale * kHexDisplacementMaxFactor;
        minSignedHeight = (std::min)(minSignedHeight, (std::min)(hexLow, hexHigh));
        maxSignedHeight = (std::max)(maxSignedHeight, (std::max)(hexLow, hexHigh));
    };

    const auto* displacement = DisplacementMaterial(entity, 0);
    if (displacement)
    {
        accumulateDisplacementScale(displacement->Editing.DisplacementScale);
    }
    if (ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        for (size_t i = 1; i < material.MaterialSlots.size(); ++i)
        {
            if (const auto* section = DisplacementMaterial(entity, i))
            {
                accumulateDisplacementScale(section->Editing.DisplacementScale);
            }
        }
    }

    if (maxAbsDisplacement > 0.0f)
    {
        if (isPlanePrimitive)
        {
            // Plane の法線は +Y のみ。六角ストキャスティック変位の非対称な高さ範囲を Y 軸だけに反映する。
            const float minY = (center.y - extents.y) + minSignedHeight;
            const float maxY = (center.y + extents.y) + maxSignedHeight;
            center.y = 0.5f * (minY + maxY);
            extents.y = 0.5f * (maxY - minY);
        }
        else
        {
            const float displacementPadding = maxAbsDisplacement * kGeneralDisplacementScaleFactor;
            extents.x += displacementPadding;
            extents.y += displacementPadding;
            extents.z += displacementPadding;
        }
    }
    if (!ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        return true;
    }
    const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
    const auto padding =
        Procedural::GetDeformationBoundsPadding({motion.Method,
                                                 {motion.Amplitude.x, motion.Amplitude.y, motion.Amplitude.z},
                                                 motion.Speed,
                                                 motion.SpatialFrequency,
                                                 motion.Seed});
    extents.x += padding.X;
    extents.y += padding.Y;
    extents.z += padding.Z;
    return true;
}

void VertexDeformation::ResetHistory(EntityID entity)
{
    for (auto& [key, history] : g_History)
    {
        if (get<0>(key) == entity)
        {
            history.Valid = false;
        }
    }
}

bool VertexDeformation::GetPixelDetail(EntityID entity, XMFLOAT4& detail0, XMFLOAT4& detail1)
{
    detail0 = {-1.0f, 0.0f, 0.0f, 0.0f};
    detail1 = {};
    const auto find = [&](EntityID owner, int lod) {
        const GeometryKey key(owner, kPrimitiveMesh, lod);
        const auto found = g_PixelDetails.find(key);
        if (found == g_PixelDetails.end() || found->second.Detail0.x < 0 ||
            (owner != entity && found->second.Detail1.x > 0.0f))
        {
            return false;
        }
        VertexDeformationView geometry;
        if (!Resolve(key, geometry))
        {
            return false;
        }
        detail0 = found->second.Detail0;
        detail1 = found->second.Detail1;
        return true;
    };
    if (g_PixelDetails.empty())
    {
        return false; // 毎フレーム全オブジェクトで呼ばれるので、変位がないときはすぐ戻る
    }
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        // タイル専用のジオメトリ（ワールド連続）→ 本体の LOD のジオメトリ → 本体
        const auto& chunk = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity);
        if (find(entity, -1))
        {
            return true;
        }
        if (chunk.MeshSource == g_kINVALID_ENTITY)
        {
            return false;
        }
        return (chunk.PlaneLod != 0 && find(chunk.MeshSource, static_cast<int>(chunk.PlaneLod))) ||
               find(chunk.MeshSource, -1);
    }
    return find(entity, -1);
}

void VertexDeformation::Shutdown()
{
    g_Frames = {};
    g_SharedGeometry.clear();
    g_TilePools.clear();
    g_PixelDetails.clear();
    for (auto& ring : g_ConstantRings)
    {
        for (auto& page : ring.Pages)
        {
            page->Unmap(0, nullptr);
        }
        ring = {};
    }
    g_History.clear();
    g_Pipeline.Reset();
    g_MeshletBoundsPipeline.Reset();
    g_MeshletPartition.Reset();
    g_RealtimePipeline.Reset();
    g_LatticePipeline.Reset();
    g_LatticeScratch.Reset();
    g_LatticeCapacity = 0;
    g_LatticeCursor = 0;
    g_RetiredLattice.clear();
    g_Root.Reset();
    g_Dispatches = 0;
    g_Revision = 0;
    g_HasDisplacedPlane = false;
    g_NativeDisplacement.clear();
}

UINT VertexDeformation::GetDispatchCount()
{
    return g_Dispatches;
}




