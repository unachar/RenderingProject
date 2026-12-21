#pragma once
// ============================================================================
// UNA スクリプトから呼ぶゲーム向けランタイム機能（Unity / Verse の API 群に相当）
//  ・Time：フレーム数・起動からの実時間
//  ・Random：乱数（Unity の Random.Range などと同じ意味）
//  ・Physics：コライダーへのレイキャスト / 球の重なり判定 / 重力の変更
//  ・Audio：WAV の効果音・BGM 再生（XAudio2）
//  ・Entity：遅延破棄・子の列挙
// 再生セッション（Play〜Stop）単位の状態を持ち、ResetPlaySession で元に戻す。
// ============================================================================
#include "ecs.h"
#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Una::GameServices
{
    // ---- 再生セッション ----
    // 再生の開始・停止時に呼ぶ。音を止め、変更した重力を戻し、遅延破棄の予約を捨てる。
    void ResetPlaySession();
    // 毎フレーム（スクリプトの OnUpdate より前）に呼ぶ。フレーム数を進め、期限の来た遅延破棄を実行する。
    void AdvanceFrame(float deltaTime);

    // ---- Time ----
    int32_t GetFrameCount();
    float GetRealtimeSinceStartup();

    // ---- Random ----
    float RandomValue();                             // [0, 1]
    float RandomRange(float minValue, float maxValue); // [min, max]
    int32_t RandomRangeInt(int32_t minValue, int32_t maxValue); // [min, max)（Unity と同じく max は含まない）
    DirectX::XMFLOAT3 RandomInsideUnitSphere();
    DirectX::XMFLOAT3 RandomOnUnitSphere();
    DirectX::XMFLOAT2 RandomInsideUnitCircle();
    void SetRandomSeed(int32_t seed);

    // ---- Entity ----
    // 予約時と同じ世代のみ破棄。ID の再利用・復元や Play 終了で予約は無効になる。
    void DestroyEntityAfter(EntityID entity, float delaySeconds);
    // 親が parent の Entity を ID 順で返す
    std::vector<EntityID> GetChildren(EntityID parent);
    int32_t GetChildCount(EntityID parent);
    EntityID GetChild(EntityID parent, int32_t index);
    EntityID FindChildByName(EntityID parent, const std::string& name);

    // ---- Physics ----
    struct RaycastHit
    {
        EntityID HitEntity = g_kINVALID_ENTITY;
        DirectX::XMFLOAT3 Point = {0.0f, 0.0f, 0.0f};
        DirectX::XMFLOAT3 Normal = {0.0f, 0.0f, 0.0f};
        float Distance = 0.0f;
    };

    constexpr uint32_t kAllCollisionLayers = 0xffffu;

    // Physics コンポーネント（UsePhysics = true）のコライダーにレイを飛ばし、最も近い当たりを返す。
    // ignoreEntity（通常は呼び出し元の self）は対象から外す。結果は GetLastRaycastHit でも取れる。
    bool Raycast(const DirectX::XMFLOAT3& origin, const DirectX::XMFLOAT3& direction, float maxDistance,
                 uint32_t layerMask, EntityID ignoreEntity, RaycastHit& outHit);
    const RaycastHit& GetLastRaycastHit();
    // 球と重なるコライダーのうち、中心が最も近い Entity を返す（なければ無効な Entity）
    EntityID OverlapSphereNearest(const DirectX::XMFLOAT3& center, float radius, uint32_t layerMask,
                                  EntityID ignoreEntity);
    DirectX::XMFLOAT3 GetGravity();
    // 再生中だけの変更。ResetPlaySession で再生前の重力に戻る
    void SetGravity(const DirectX::XMFLOAT3& gravity);

    // ---- Audio（PCM16 / float32 の WAV のみ） ----
    bool PlayOneShot(const std::string& path, float volume);
    bool PlayMusic(const std::string& path, bool loop);
    void StopMusic();
    void SetMusicVolume(float volume);
    void StopAllAudio();
}
