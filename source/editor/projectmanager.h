#pragma once

#include "ecs.h"
#include "componentmanager.h"
#include "daynightcycle.h"
#include "localheightfog.h"
#include <vector>

enum class ProjectPlayState : int
{
    Edit = 0,
    Playing = 1,
    Paused = 2,
};

class ProjectManager final
{
    struct RuntimeSnapshot
    {
        EntityID Entity = g_kINVALID_ENTITY;
        bool HasTransform = false;
        TransformComponent Transform{};
        bool HasAnimation = false;
        AnimationModelComponent Animation{};
        bool HasCamera = false;
        CameraComponent Camera{};
        bool HasPostProcess = false;
        PostProcessComponent PostProcess{};
        bool HasTimeline = false;
        TimelineComponent Timeline{};
        bool HasProceduralMotion = false;
        ProceduralMotionComponent ProceduralMotion{};
        bool HasLight = false;
        LightComponent Light{};
        bool HasMaterial = false;
        MaterialComponent Material{};
    };

    inline static ProjectPlayState s_State = ProjectPlayState::Edit;
    inline static vector<RuntimeSnapshot> s_RuntimeSnapshots{};
    inline static uint64_t s_PlaySession = 0;
    inline static DayNightCycle::Settings s_EditorDayNight{};
    inline static vector<LocalHeightFogVolume> s_EditorFog{};
    inline static EntityID s_RestoreMainCamera = g_kINVALID_ENTITY; // PlayWithCamera の前のメインゲームカメラ
    inline static bool s_RestoreMainCameraPending = false;
    // UE の Simulate（ゲームカメラに切り替えず、エディターカメラのまま実行）
    inline static bool s_Simulating = false;
    // UE の Eject（F8）：再生中にゲームカメラから離れ、エディターカメラで操作する
    inline static bool s_Ejected = false;

    static void CaptureRuntimeState();
    static void RestoreRuntimeState();

  public:
    static void Init();
    static void Uninit();

    static void Play();
    static void Stop();
    static void TogglePlay();
    static void TogglePause();
    // #12 ここから再生：今のビューポート（エディターカメラ）の位置と向きにゲームカメラを置いて再生
    static void PlayFromEditorView();
    // #12 選択中のカメラで再生：停止すると元のメインゲームカメラに戻す
    static void PlayWithCamera(EntityID camera);
    // UE の Simulate：エディターカメラのまま実行する（停止で元に戻る）
    static void Simulate();
    // UE の Eject / Possess（F8）。Play 中だけ有効（Simulate は常にエディターカメラ）
    static void ToggleEject();
    static bool IsSimulating()
    {
        return s_State != ProjectPlayState::Edit && s_Simulating;
    }
    static bool IsEjected()
    {
        return s_State != ProjectPlayState::Edit && s_Ejected;
    }
    // 実行中でも、ビューポートをエディターカメラで操作する状態か（Simulate / Eject 中）
    static bool UsesEditorCamera()
    {
        return s_State == ProjectPlayState::Edit || s_Simulating || s_Ejected;
    }
    // 停止時の復元の直前 / 直後に呼ぶフック（エディターが「変更を保持」を実装する）
    inline static void (*s_BeforeRestore)() = nullptr;
    inline static void (*s_AfterRestore)() = nullptr;

    static ProjectPlayState GetPlayState()
    {
        return s_State;
    }

    static bool IsPlaying()
    {
        return s_State != ProjectPlayState::Edit;
    }

    static bool IsPaused()
    {
        return s_State == ProjectPlayState::Paused;
    }

    static bool IsSimulationRunning()
    {
        return s_State == ProjectPlayState::Playing;
    }

    static uint64_t GetPlaySession()
    {
        return s_PlaySession;
    }
};

