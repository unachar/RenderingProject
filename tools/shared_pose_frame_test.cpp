// Compiled by test_shared_pose_frame.py with the real production update loop and playback clocks.
// Scripted projection and readback inputs isolate scheduling; this is not a DX math or timing benchmark.
#include "sharedposeframe.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <string>
#include <tuple>
#include <vector>

using namespace std;
using EntityID = uint32_t;
struct XMFLOAT3 { float x{}, y{}, z{}; };
struct XMVECTOR { float y{}, w{}; };
struct XMMATRIX { XMVECTOR r[4]{}; };
static XMMATRIX XMMatrixIdentity() { XMMATRIX m{}; m.r[1].y = 1; m.r[3].w = 1; return m; }
static XMMATRIX operator*(XMMATRIX m, XMMATRIX) { return m; }  // all views are identity
static XMMATRIX XMLoadFloat4x4(const XMMATRIX* m) { return *m; }
static XMVECTOR XMLoadFloat3(const XMFLOAT3*) { return {}; }
static XMVECTOR XMVector3TransformCoord(XMVECTOR, XMMATRIX m) { return m.r[3]; }
static XMVECTOR XMVector4Transform(XMVECTOR v, XMMATRIX) { return v; }
static float XMVectorGetY(XMVECTOR v) { return v.y; }
static float XMVectorGetW(XMVECTOR v) { return v.w; }

struct TransformComponent { XMFLOAT3 Position{}; XMMATRIX WorldMatrix = XMMatrixIdentity(); };
struct LODComponent { bool UseLOD{true}; float Lod1Distance{15}, Lod2Distance{50}; };
struct InstancingComponent { bool UseInstancing{true}; };
struct CameraComponent {};
struct AnimationPlaybackLayer {
    string AnimationName; float CurrentTime;
    bool operator==(const AnimationPlaybackLayer&) const = default;
};
struct AnimationModelComponent {
    struct { bool Active{}, Tracking{}; EntityID Owner{~0u}, Target{}; int PoseModelId{-1}, Settings{}, State{}; } LookAt;
    int ModelId{};
    vector<string> Animations;
    string CurrentAnimation, NextAnimation;
    vector<AnimationPlaybackLayer> ActiveAnimationLayers;
    float CurrentTime{}, NextTime{}, Speed{1}, BlendRate{};
    bool IsPlaying{true}, TimelineDriven{};
};
struct Actor {
    bool hasTransform{true}, instanced{true}, hasLod{}, visible{true};
    TransformComponent transform; LODComponent lod; InstancingComponent instance;
    AnimationModelComponent anim;
};
static vector<Actor> actors;
static vector<EntityID> order, visibility;
static bool cameraAvailable;
static EntityID camera = ~0u;
static TransformComponent cameraTransform;
static int cameraCalls, projections;
using Pose = tuple<int,string,float,string,float,float,vector<AnimationPlaybackLayer>>;
static vector<Pose> poses;
struct AnimationModelResource {
    int id{};
    XMFLOAT3 GetAabbExtents() const { ++projections; return {0,1,0}; }
    XMFLOAT3 GetAabbCenter() const { return {}; }
    void RestoreLookAtPose() {}
    void UpdateBoneMatrices(const vector<AnimationPlaybackLayer>& layers) {
        poses.emplace_back(id, "",0,"",0,0,layers);
    }
    void UpdateBoneMatrices(const char* a,float t,const char* b,float t2,float blend) {
        poses.emplace_back(id, a,t,b,t2,blend,vector<AnimationPlaybackLayer>{});
    }
};
struct ModelManager {
    static AnimationModelResource* GetAnimModel(int id) {
        if (id < 0 || id == 992) return nullptr;
        static map<int,AnimationModelResource> models;
        return &models.try_emplace(id, AnimationModelResource{id}).first->second;
    }
};
struct Animator {
    static bool LookAt(EntityID,EntityID,int) { return false; }
    static void Update(CameraComponent&,TransformComponent&,float) { ++cameraCalls; }
    static void Play(AnimationModelComponent&,const string&,bool restart = false);
    static void Update(AnimationModelComponent&,float);
};
#include "clock_body.inc"
struct ComponentManager {
    template<class T> static bool HasComponent(EntityID e) {
        if constexpr (is_same_v<T,TransformComponent>) return e == camera ? cameraAvailable : actors[e].hasTransform;
        if constexpr (is_same_v<T,LODComponent>) return actors[e].hasLod;
        if constexpr (is_same_v<T,InstancingComponent>) return actors[e].instanced;
    }
    template<class T> static T& GetComponentUnchecked(EntityID e) {
        if constexpr (is_same_v<T,TransformComponent>) return e == camera ? cameraTransform : actors[e].transform;
        if constexpr (is_same_v<T,LODComponent>) return actors[e].lod;
        if constexpr (is_same_v<T,InstancingComponent>) return actors[e].instance;
        if constexpr (is_same_v<T,AnimationModelComponent>) return actors[e].anim;
    }
    template<class T,class F> static void ForEachComponent(F f) { for (auto i:order) f(i,actors[i].anim); }
    template<class T,class U,class F> static void ForEach(F f) { CameraComponent c; if (cameraAvailable) f(camera,c,cameraTransform); }
};
struct World {
    static float GetDeltaTime() { return .125f; }
    template<class T> static const vector<EntityID>& GetView() { return order; }
};
struct Camera {
    static EntityID GetCameraEntity() { return camera; }
    static void GetCameraMatrices(EntityID,XMMATRIX& v,XMMATRIX& p) { v=p=XMMatrixIdentity(); }
};
struct InstancingSystem { static bool IsEntityVisible(EntityID e) { visibility.push_back(e); return actors[e].visible; } };
struct GraphicsDevice { static int GetHeight() { return 1; } };
struct AnimationSystem { void Update(); };
#include "update_body.inc"

enum class Scene { Mixed, Crowd, Unique };
struct Totals { int oldChecks{}, newChecks{}, polls{}, poses{}, clocks{}; };
static Totals Run(Scene scene, int count, int frames, uint64_t& frame)
{
    vector<Actor> oracle(count);
    order.resize(count);
    iota(order.begin(),order.end(),0);
    const float heights[]{0, 8, 23.99f, 24, 63.99f, 64, 120};
    for (int i=0; i<count; ++i) {
        auto& e = oracle[i]; auto& a = e.anim;
        a.ModelId = scene == Scene::Crowd ? i%24 : scene == Scene::Unique ? 2048+i : i%19;
        a.CurrentAnimation = "clip"+to_string(i);
        if (scene == Scene::Mixed) {
            if (i%17==0) a.ModelId=1024+i%3;
            if (i%19==0) a.ModelId=numeric_limits<int>::max();
            if (i%29==0) a.ModelId=992;
            if (i%31==0) a.ModelId=-1;
            if (i%7==0) a.NextAnimation="blend";
            if (i%9==0) a.ActiveAnimationLayers={{a.CurrentAnimation, .5f},{"walk",1}};
            if (i%43==0) { a.CurrentAnimation.clear(); a.Animations={"auto"}; }
            if (i%59==0) { a.CurrentAnimation.clear(); a.Animations.clear(); a.ActiveAnimationLayers.clear(); }
            a.Speed = (i%5-2)*.5f; a.IsPlaying = i%13!=0; a.TimelineDriven=i%11==0;
            e.hasTransform = i%10!=0; e.hasLod=i%3!=0; e.lod.UseLOD=i%13!=0;
            e.instanced = i%7!=0; e.instance.UseInstancing=i%5!=0;
            // Some groups start with invisible, LOD-ineligible, or unshared instances.
            e.visible = i%6!=1;
            e.transform.Position.x = i%2 ? 36 : 61;
            e.transform.WorldMatrix.r[1].y = heights[i%7];
            e.transform.WorldMatrix.r[3].w = i%11 ? 1.f : -1.f;
        } else {
            e.transform.WorldMatrix.r[1].y = 64; // All actors pass screen LOD, independent of phase.
        }
    }
    actors=oracle;
    Totals totals;
    for (int f=0; f<frames; ++f) {
        ++frame;
        cameraAvailable = scene != Scene::Mixed || f%5!=2;
        if (scene == Scene::Mixed && f%3==1) {
            reverse(order.begin(),order.end());
            for (auto* data : {&actors, &oracle}) {
                auto& changed = (*data)[5];
                changed.anim.ModelId = f%2 ? 1023 : 1024;
                changed.anim.CurrentAnimation = "switched"+to_string(f);
                (*data)[1].visible=!(*data)[1].visible;
            }
        }
        vector<Pose> expect;
        vector<EntityID> polls;
        unordered_set<int> claimed;
        for (auto i:order) {
            auto& e=oracle[i]; auto& a=e.anim;
            if (!ModelManager::GetAnimModel(a.ModelId)) continue;
            if (a.CurrentAnimation.empty() && a.ActiveAnimationLayers.empty() && !a.Animations.empty()) Animator::Play(a,a.Animations.front());
            if (a.CurrentAnimation.empty() && a.ActiveAnimationLayers.empty()) continue;
            Animator::Update(a,World::GetDeltaTime()); ++totals.clocks;
            if (cameraAvailable && e.hasTransform) {
                polls.push_back(i);
                if (!e.visible) continue;
                ++totals.oldChecks;
                float far=e.hasLod && e.lod.UseLOD ? max(e.lod.Lod1Distance,e.lod.Lod2Distance) : 35;
                auto& m=e.transform.WorldMatrix;
                float h=m.r[3].w>0 ? fabsf(m.r[1].y)/m.r[3].w : 0;
                unsigned stride=h>0 ? (h<24 ? 4: h<64 ? 2:1) : (e.transform.Position.x>far ? 2:1);
                if ((frame+i)%stride) continue;
            }
            if (e.instanced && e.instance.UseInstancing && !claimed.insert(a.ModelId).second) continue;
            if (a.ActiveAnimationLayers.size()>1) expect.emplace_back(a.ModelId,"",0,"",0,0,a.ActiveAnimationLayers);
            else expect.emplace_back(a.ModelId,a.CurrentAnimation,a.CurrentTime,
                a.NextAnimation.empty()?a.CurrentAnimation:a.NextAnimation,
                a.NextAnimation.empty()?a.CurrentTime:a.NextTime,a.BlendRate,vector<AnimationPlaybackLayer>{});
        }
        poses.clear(); visibility.clear(); cameraCalls=projections=0;
        AnimationSystem().Update();
        assert(poses==expect && visibility==polls && cameraCalls==static_cast<int>(cameraAvailable));
        for (int i=0; i<count; ++i) {
            const auto& a=actors[i].anim; const auto& b=oracle[i].anim;
            assert(tie(a.CurrentAnimation,a.NextAnimation,a.CurrentTime,a.NextTime,a.BlendRate,a.IsPlaying,a.ActiveAnimationLayers)
                == tie(b.CurrentAnimation,b.NextAnimation,b.CurrentTime,b.NextTime,b.BlendRate,b.IsPlaying,b.ActiveAnimationLayers));
        }
        totals.newChecks+=projections; totals.polls+=static_cast<int>(polls.size()); totals.poses+=static_cast<int>(poses.size());
    }
    return totals;
}

int main()
{
    uint64_t frame=0;
    for (auto scene : {Scene::Crowd,Scene::Unique,Scene::Mixed}) {
        auto result=Run(scene,scene==Scene::Mixed ? 513 : 3072,scene==Scene::Mixed ? 15 : 8,frame);
        assert(result.newChecks < result.oldChecks);
        if (scene==Scene::Unique) assert(result.newChecks==result.oldChecks*3/4);
        if (scene==Scene::Crowd) assert(result.newChecks==144 && result.poses==192);
        cout<<(scene==Scene::Mixed ? "mixed" : scene==Scene::Unique ? "unique" : "crowd")<<": projected bounds "
            <<result.oldChecks<<" -> "<<result.newChecks<<"; unchanged ordered polls "<<result.polls
            <<", pose submissions "<<result.poses<<", playback updates "<<result.clocks<<"\n";
    }
}
