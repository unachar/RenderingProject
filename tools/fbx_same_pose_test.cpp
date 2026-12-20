// The test driver generates entry.inc from the two production UpdateBoneMatrices overloads.
#include <assimp/anim.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>
using namespace std;

struct VmdAnimation {};
struct AnimationPlaybackLayer { string AnimationName; float CurrentTime; };
namespace AnimationCompression {
    struct LocalPose { aiQuaternion Rotation; aiVector3D Position; };
    struct FbxAclClip {
        unordered_map<const aiNodeAnim*, unsigned> indices;
        unsigned FindChannel(const aiNodeAnim* ch) const {
            const auto it = indices.find(ch);
            return it == indices.end() ? UINT32_MAX : it->second;
        }
    };
}
static unsigned sampleCalls, channelLookups;
static aiMatrix4x4 MakeAiIdentityMatrix() { return {}; }
struct Bone { aiMatrix4x4 BindLocalMatrix, AnimationMatrix; };
struct AnimationModelResource {
    struct Scene { int* mRootNode = nullptr; } scene;
    Scene* m_AiScene = &scene;
    bool m_HasCachedLayeredPose{}, m_UseLayeredVmdIk{}, m_HasCachedPose{}, m_HasImportedVmdMorphs{};
    string m_LastPoseAnimation1, m_LastPoseAnimation2;
    float m_LastPoseFrame1{}, m_LastPoseFrame2{}, m_LastPoseBlendRate{};
    unordered_map<string,Bone> m_Bone;
    unordered_map<const aiAnimation*, unordered_map<string,aiNodeAnim*>> m_NodeAnimChannelCache;
    unordered_map<string,aiAnimation*> clips;
    unordered_map<const aiAnimation*,AnimationCompression::FbxAclClip> m_AclClips;
    vector<AnimationCompression::LocalPose> m_AclPoseScratch1, m_AclPoseScratch2;
    unsigned uploads{}, hierarchy{};
    aiNodeAnim* FindNodeAnimChannelCached(aiAnimation*, const string&);
    aiAnimation* GetAnimation(const string& s) { auto i=clips.find(s); return i == clips.end() ? nullptr : i->second; }
    bool TrySampleAclClip(aiAnimation* a,float t,vector<AnimationCompression::LocalPose>& out) {
        if (!a || !m_AclClips.count(a)) return false;
        out.resize(a->mNumChannels/2);
        for (unsigned j=0; j<out.size(); ++j) {
            out[j].Rotation=aiQuaternion(aiVector3D(0,1,0),t*0.07f+j*0.11f);
            out[j].Position=aiVector3D(t-j,j+0.5f,1.25f*t);
        }
        return true;
    }
    VmdAnimation* FindVmdAnimation(const string&) { return nullptr; }
    void UpdateVmdBoneMatrices(const VmdAnimation*,float,const VmdAnimation*,float,float) { abort(); }
    void UpdateVmdBoneMatrices(const vector<AnimationPlaybackLayer>&) { abort(); }
    void ApplyImportedVmdMorphs(const vector<int>&) { abort(); }
    void UpdateBoneMatrix(int*,aiMatrix4x4) { ++hierarchy; }
    void WriteBoneMatricesToBuffer() { ++uploads; }
    void UpdateBoneMatrices(const char*,float,const char*,float,float);
    void UpdateBoneMatrices(const vector<AnimationPlaybackLayer>&);
    void Legacy(const char*,float,const char*,float,float);
    void Legacy(const vector<AnimationPlaybackLayer>&);
};
#include "entry.inc"

static void require(bool ok, const char* problem) {
    if (!ok) { fprintf(stderr, "%s\n",problem); exit(2); }
}
static unique_ptr<aiAnimation> makeClip(unsigned n,float seed) {
    auto a=make_unique<aiAnimation>();
    a->mNumChannels=n; a->mChannels=new aiNodeAnim*[n]; a->mTicksPerSecond=seed ? 0 : 30;
    for(unsigned j=0;j<n;++j) {
        auto ch=a->mChannels[j]=new aiNodeAnim;
        ch->mNodeName.Set("b"+to_string(j));
        const unsigned k=1+(j*19)%99;
        const auto makeKeys=[&](auto*& keys, unsigned& count, unsigned len, auto value) {
            using Key = remove_pointer_t<remove_reference_t<decltype(keys)>>;
            count=len;
            if (!len) return;
            keys=new Key[len];
            for(unsigned i=0;i<len;++i) {
                // Duplicate and fractional ticks exercise <= ties and subframes.
                keys[i].mTime=static_cast<double>(i/2)*0.5;
                keys[i].mValue=value(i);
            }
        };
        makeKeys(ch->mPositionKeys,ch->mNumPositionKeys,j%5 ? k : 0,[&](unsigned i) {
            return aiVector3D(i*0.13f-j+seed,0.17f*j+seed,20.f/(i+1));});
        makeKeys(ch->mRotationKeys,ch->mNumRotationKeys,j%7 ? k : 1,[&](unsigned i) {
            auto q=aiQuaternion(aiVector3D(1,0,0),i*0.07f+j*0.1f+seed);
            if (i%3==0) return aiQuaternion(-q.w,-q.x,-q.y,-q.z);
            return q;});
        makeKeys(ch->mScalingKeys,ch->mNumScalingKeys,j%4 ? k : 0,[&](unsigned i) {
            return aiVector3D((j%2?-1.f:1.f)*(0.9f+i*0.01f),0.4f+j*0.02f,1.f+seed);});
    }
    return a;
}
static void setup(AnimationModelResource& m,aiAnimation* a,aiAnimation* b,unsigned n,bool acl) {
    m.clips={{"A",a},{"alias",a},{"B",b}};
    if(acl) {
        for(auto c:{a,b}) {
            auto& map=m.m_AclClips[c].indices;
            for(unsigned j=0;j<c->mNumChannels;++j) if(j%3) map.emplace(c->mChannels[j],j);
        }
    }
    for(unsigned i=0;i<n;++i) {
        auto& bind=m.m_Bone["b"+to_string(i)].BindLocalMatrix;
        bind=aiMatrix4x4(aiVector3D(i%7 ? 1.1f : -0.7f,0.5f,1.2f),
                         aiQuaternion(aiVector3D(0,0,1),i*0.13f),aiVector3D(i+0.2f,-3,i*0.03f));
        if(i%5==1) bind.b3+=0.07f; // Non-TRS bind must still use legacy decompose/recompose.
    }
}
int main() {
    constexpr unsigned n=128;
    auto a=makeClip(n-7,0),b=makeClip(n-16,0.11f);
#ifdef TIMING
    AnimationModelResource old,now; setup(old,a.get(),b.get(),n,false);setup(now,a.get(),b.get(),n,false);
    array<double,9> before{},after{}; double checksum=0;
    for(unsigned round=0;round<10;++round) for(unsigned j=0;j<2;++j) {
        bool next=(j+round)%2; auto& m=next?now:old;
        auto t0=chrono::steady_clock::now();
        for(unsigned i=0;i<600;++i) {
            const float t=(i%127)/150.f;
            if(next) m.UpdateBoneMatrices("A",t,"A",t,0); else m.Legacy("A",t,"A",t,0);
            checksum+=m.m_Bone.at("b33").AnimationMatrix.a4;
        }
        if(round) (next?after:before)[round-1]=chrono::duration<double,micro>(chrono::steady_clock::now()-t0).count()/600.;
    }
    sort(before.begin(),before.end());sort(after.begin(),after.end());
    printf("same clip/time, 128 bones: CPU median %.2f -> %.2f us/pose (9 paired batches, guard %.3f)\n",
           before[4],after[4],checksum);
#else
    unsigned cases=0,bones=0,sameOld=0,sameNew=0,otherOld=0,otherNew=0;
    for(bool acl:{false,true}) {
        AnimationModelResource old,now; setup(old,a.get(),b.get(),n,acl);setup(now,a.get(),b.get(),n,acl);
        auto test=[&](auto before,auto after,bool identical) {
            sampleCalls=channelLookups=0; before(); unsigned s=sampleCalls,l=channelLookups;
            sampleCalls=channelLookups=0; after();
            require(old.hierarchy==now.hierarchy && old.uploads==now.uploads,"commit/cache mismatch");
            for(auto& [name,bone]:now.m_Bone) {
                require(memcmp(&bone.AnimationMatrix,&old.m_Bone.at(name).AnimationMatrix,sizeof(aiMatrix4x4))==0,"pose mismatch");
            }
            if(identical) {sameOld+=s;sameNew+=sampleCalls;} else {otherOld+=s;otherNew+=sampleCalls;}
            require(sampleCalls==(identical ? s/2 : s),"unexpected per-bone sample count");
            require(channelLookups==(identical ? l/2 : l),"unexpected channel lookup count");
            ++cases; bones+=n;
        };
        for(float t:{-1.f,-0.f,0.f,nextafterf(1.f/60,0.f),1.f/60,nextafterf(1.f/60,1.f),0.5f,1.f,1.e5f})
            for(const char* name:{"A","alias","B","missing"}) for(float blend:{-0.1f,0.f,0.3f,1.f,1.1f}) {
                for(float u:{t,nextafterf(t,1000000.f)}) {
                    test([&]{old.Legacy("A",t,name,u,blend);},[&]{now.UpdateBoneMatrices("A",t,name,u,blend);},
                         now.GetAnimation("A")==now.GetAnimation(name) && t==u);
                }
            }
        for(unsigned i=0;i<16;++i) {
            vector<AnimationPlaybackLayer> layers={{"B",0.3f},{"A",i/20.f}};
            if(i%2) layers.erase(layers.begin());
            test([&]{old.Legacy(layers);},[&]{now.UpdateBoneMatrices(layers);},true);
            test([&]{old.Legacy(layers);},[&]{now.UpdateBoneMatrices(layers);},true); // cached frame
        }
        // Force real work for tiny time differences inside the ordinary frame-cache epsilon.
        const float t=0.5f;
        for(float u:{nextafterf(t,0.f),nextafterf(t,1.f)}) {
            old.m_HasCachedPose=now.m_HasCachedPose=false;
            test([&]{old.Legacy("A",t,"alias",u,0.6f);},[&]{now.UpdateBoneMatrices("A",t,"alias",u,0.6f);},false);
        }
    }
    printf("%u entries / %u bone matrices bit-identical. Same sample calls %u -> %u; other calls %u -> %u\n",
           cases,bones,sameOld,sameNew,otherOld,otherNew);
#endif
}
