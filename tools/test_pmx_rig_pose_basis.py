"""Check per-rig pose conversion against the former per-body algorithm using DirectXMath.
python3 tools/test_pmx_rig_pose_basis.py --directxmath /path/to/Inc --sal /path/with/sal.h [--bench]
Mocks record the backend/model boundary; these are CPU tests, not physics backend or game timings.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "source/systems/physicssystem.cpp").read_text(encoding="utf-8-sig")
conversion = src.split("PhysicsTransform DecomposePhysicsTransform(", 1)[1].split("\n}", 1)[1].split("XMMATRIX BuildPmxTransform", 1)[0]
apply = src[src.index("void PmxBoneRig::Apply("):src.index("void PhysicsSystem::StepFixed(")]
prefix = r"""
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>
#include "transformmath.h"
using namespace DirectX;
struct TransformComponent {
    XMFLOAT3 Position, Rotation, Scale, AffinePosition{}, AffineRotation{}, AffineScale{};
    bool HasAffineWorld = false;
    XMFLOAT4X4 WorldMatrix{};
};
struct PhysicsTransform { XMFLOAT3 Position{}; XMFLOAT4 Rotation{}; };
struct BodyRuntime { unsigned Body, Operation; std::string BoneName; XMFLOAT4X4 InverseOffset; };
constexpr unsigned kInvalidPhysicsBody = 0;
struct IPhysicsBackend {
    mutable std::vector<unsigned> reads;
    std::vector<PhysicsTransform> poses;
    bool GetBodyTransform(unsigned id, PhysicsTransform& out) const {
        reads.push_back(id);
        if (id % 7 == 0) return false;
        out=poses[id]; return true;
    }
};
struct Entry { std::string name; XMFLOAT4X4 matrix; bool preserve; };
struct AnimationModelResource {
    std::vector<Entry> writes;
    int commits = 0;
    bool SetBoneGlobalTransform(const std::string& name, const XMFLOAT4X4& m, bool p) {
        writes.push_back({name,m,p}); return name != "missing";
    }
    void CommitPhysicsPose() { ++commits; }
};
struct PmxBoneRig {
    std::vector<BodyRuntime> m_Bodies;
    void Apply(const IPhysicsBackend&, AnimationModelResource&, const TransformComponent&) const;
    void Legacy(const IPhysicsBackend&, AnimationModelResource&, const TransformComponent&) const;
};
static unsigned worlds, rotations;
static XMMATRIX BuildEntityWorld(const TransformComponent& t) {
#ifndef TIMING
    ++worlds;
#endif
    return TransformMath::World(t);
}
static XMMATRIX BuildEntityRotation(const TransformComponent& t) {
#ifndef TIMING
    ++rotations;
#endif
    return TransformMath::RotationXYZ(t.Rotation);
}
"""
suffix = r"""
void PmxBoneRig::Legacy(const IPhysicsBackend& backend, AnimationModelResource& model,
                        const TransformComponent& transform) const {
    bool changed=false;
    for (const auto& b:m_Bodies) {
        if (!b.Operation || !b.Body || b.BoneName.empty()) continue;
        PhysicsTransform p{};
        if (!backend.GetBodyTransform(b.Body,p)) continue;
        XMVECTOR det{};
        auto inv=XMMatrixInverse(&det,BuildEntityWorld(transform));
        auto position=XMVector3TransformCoord(XMLoadFloat3(&p.Position),inv);
        auto rot=XMMatrixRotationQuaternion(XMLoadFloat4(&p.Rotation))*XMMatrixTranspose(BuildEntityRotation(transform));
        XMFLOAT3 v; XMStoreFloat3(&v,position);
        auto rigid=rot*XMMatrixTranslation(v.x,v.y,v.z);
        XMFLOAT4X4 stored; XMStoreFloat4x4(&stored,XMLoadFloat4x4(&b.InverseOffset)*rigid);
        changed|=model.SetBoneGlobalTransform(b.BoneName,stored,b.Operation==2);
    }
    if(changed) model.CommitPhysicsPose();
}
int main() {
    IPhysicsBackend backend; backend.poses.resize(257); PmxBoneRig rig;
    for(unsigned i=1;i<backend.poses.size();++i) {
        auto& p=backend.poses[i]; float f=i*0.03f;
        p.Position={f,-f+0.2f,f*13}; XMStoreFloat4(&p.Rotation,XMQuaternionRotationRollPitchYaw(f,2*f,-3*f));
    }
    size_t before=0,after=0,verified=0;
    for (unsigned group=0;group<8;++group) {
        rig.m_Bodies.clear();
        for(unsigned i=1;i<=(group==0 ? 0u : group==1 ? 1u : 256u);++i) {
            BodyRuntime b{i, 1+i%2,"bone"+std::to_string(i%13),{}};
            if (group==2) b.Operation=0;
            if (group==3) b.Body=7;
            if (group==4) b.BoneName="missing";
            if (group==5) {if(i%3==0)b.Body=0; if(i%4==0)b.BoneName=""; if(i%5==0)b.Operation=0;}
            XMStoreFloat4x4(&b.InverseOffset,XMMatrixTranslation(i*0.4f,-1.2f,i)*XMMatrixRotationX(i*0.019f));
            rig.m_Bodies.push_back(b);
        }
        for(unsigned frame=0;frame<5;++frame) {
            TransformComponent t{{37.f+frame,-12,21},{0.36f,1.25f,-0.72f},{1,2,-0.5f}};
            if(frame==1)t.Scale.x=0;
            if(frame==2)t.Rotation.y=-1.57078f;
            if(frame>=3) {
                t.HasAffineWorld=true;t.AffinePosition=t.Position;t.AffineScale=t.Scale;t.AffineRotation=t.Rotation;
                XMStoreFloat4x4(&t.WorldMatrix,TransformMath::World(t.Position,t.Rotation,t.Scale));t.WorldMatrix._12+=0.8f;
                if(frame==4)t.Position.z+=10.f;
            }
            AnimationModelResource a,b;backend.reads.clear();worlds=rotations=0;
            rig.Legacy(backend,a,t); auto reads=backend.reads; auto old=worlds;
            backend.reads.clear();worlds=rotations=0;rig.Apply(backend,b,t);
            if(reads!=backend.reads || a.commits!=b.commits || a.writes.size()!=b.writes.size()) return 2;
            for(size_t i=0;i<a.writes.size();++i) {
                if(a.writes[i].name!=b.writes[i].name || a.writes[i].preserve!=b.writes[i].preserve ||
                   std::memcmp(&a.writes[i].matrix,&b.writes[i].matrix,sizeof(XMFLOAT4X4))) return 3;
            }
#ifndef TIMING
            if(old!=a.writes.size() || worlds!=(old!=0) || rotations!=worlds) {
                std::printf("unexpected basis evaluations: %u (expected %d)\n", worlds,old!=0);return 4;
            }
#endif
            before+=old;after+=worlds;verified+=b.writes.size();
        }
    }
#ifndef TIMING
    std::printf("40 scenarios, %zu bone writes bitwise identical; basis evaluations %zu -> %zu\n",verified,before,after);
#else
    TransformComponent t{{10,5,7},{0.3f,-0.2f,0.7f},{1,2,-1}};
    std::array<double,9> oldTimes{},newTimes{}; double checksum=0;
    for(unsigned i=0;i<18;++i) {
        const bool next=((i+i/2)%2)!=0;
        AnimationModelResource m; m.writes.reserve(256);backend.reads.reserve(256);
        auto start=std::chrono::steady_clock::now();
        for(unsigned j=0;j<2000;++j) {
            m.writes.clear();backend.reads.clear();t.Position.x=10.f+j%11;
            if(next)rig.Apply(backend,m,t);else rig.Legacy(backend,m,t);
            checksum+=m.writes[j%m.writes.size()].matrix._41;
        }
        (next?newTimes:oldTimes)[i/2]=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    }
    std::sort(oldTimes.begin(),oldTimes.end());std::sort(newTimes.begin(),newTimes.end());
    std::printf("256-body CPU pose loop, 2000 iterations, median 9 pairs: %.2f -> %.2f ms (guard %.3f)\n",oldTimes[4],newTimes[4],checksum);
#endif
}
"""
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--directxmath", required=True)
parser.add_argument("--sal", required=True)
parser.add_argument("--bench", action="store_true")
args = parser.parse_args()
with tempfile.TemporaryDirectory() as d:
    test = Path(d) / "rig.cpp"
    test.write_text(prefix + conversion + apply + suffix, encoding="utf-8")
    for flags in ([[], ["-DTIMING"]] if args.bench else [[]]):
        out = Path(d) / "rig"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-O2", *flags, "-I"+args.directxmath,
                        "-I"+args.sal, "-I"+str(root / "source/ecs"), str(test), "-o", str(out)], check=True)
        subprocess.run([str(out)], check=True)
