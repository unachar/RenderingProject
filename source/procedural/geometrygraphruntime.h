#pragma once
// Geometry Graph とシーンをつなぐ。評価とメッシュレットの構築はワーカーで行い、メインスレッドは結果の差し替えだけを行う
#include "componentmanager.h"
#include "geometrygraphcomponent.h"
#include "geometrynodes/graphevaluator.h"
#include <memory>
#include <string>
#include <vector>

namespace GeometryGraphRuntime
{
    using DocumentPtr = std::shared_ptr<const GeoNodes::Document>;
    using ResultPtr = std::shared_ptr<const GeoNodes::EvalResult>;
    using Parameters = std::map<std::string, GeoNodes::SocketValue>;

    struct Status
    {
        bool Evaluating = false;
        std::string Error;    // 空 = 正常
        std::string Warning;
        size_t Triangles = 0, DrawnTriangles = 0, Instances = 0, Parts = 0, Entities = 0;
        double EvaluateMs = 0, PrepareMs = 0, PublishMs = 0;
        UINT64 GpuBytes = 0;
    };

    void Update(float deltaTime);
    void Shutdown(bool fullEngineShutdown = false); // シーンの切り替え時にも呼ぶ
    Status GetStatus(EntityID entity);
    std::vector<EntityID> Users(const std::string& path);
    bool IsGenerated(EntityID entity);
    void ReleaseId(EntityID generated);             // 生成物なら、持ち主の生成物を消して次の Update で作り直す
    EntityID OwnerOf(EntityID generated);           // 生成物をクリックしたときに選ぶオブジェクト
    bool GetLocalBounds(EntityID owner, XMFLOAT3& center, XMFLOAT3& extents);

    // 読み込み済みのグラフ（更新されたファイルは読み直す）
    DocumentPtr LoadDocument(const std::string& path, std::string& error);
    Parameters ReadParameters(const GeometryGraphComponent& component);
    void WriteParameters(GeometryGraphComponent& component, const Parameters& parameters);

    // エディターで編集中の内容を、保存しなくてもシーンへ反映する。空のポインターでファイルの内容に戻す
    void SetLiveDocument(const std::string& path, DocumentPtr document);
    void PublishLive(const std::string& path, const Parameters& parameters, const ResultPtr& result);
    // グラフが参照するシーンのオブジェクトを読み取って渡す（メインスレッドから呼ぶ）
    void PrepareSettings(GeoNodes::EvalSettings& settings, const GeoNodes::Document& document);

    EntityID CreateObject(const std::string& path, const std::string& name);
    // 結果を、グラフから切り離した通常のオブジェクトとして置く。作った個数を返す（0 = 失敗）
    size_t Bake(const GeoNodes::EvalResult& result, const std::string& name, EntityID origin, std::string& error);
}
