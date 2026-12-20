#include "pch.h"
#include "weathershelter.h"
#include "componentmanager.h"
#include "staticmodel.h"
#include "modelmanager.h"
#include "physicssystem.h"
#include "transformmath.h"
#include "editorvisibility.h"

namespace WeatherShelter
{
    namespace
    {
        using namespace DirectX;
        Vec Transform(Vec a, FXMMATRIX m, bool point)
        {
            const XMVECTOR v=XMVectorSet(float(a.x),float(a.y),float(a.z),point?1.f:0.f);
            XMFLOAT3 r;
            XMStoreFloat3(&r,point?XMVector3TransformCoord(v,m):XMVector3TransformNormal(v,m));
            return {r.x,r.y,r.z};
        }
        Probe LocalProbe(const Probe& p, FXMMATRIX inverse)
        {
            Probe result;
            result.segment=Transform(p.segment,inverse,false);
            for(unsigned i=0;i<5;++i) result.origin[i]=Transform(p.origin[i],inverse,true);
            return result;
        }
        bool Eligible(EntityID e)
        {
            return ComponentManager::HasComponent<TransformComponent>(e) && !EditorVisibility::IsHidden(e) &&
                !ComponentManager::HasComponent<LightComponent>(e) && !ComponentManager::HasComponent<CameraComponent>(e) &&
                !(ComponentManager::HasComponent<NameComponent>(e) &&
                  ComponentManager::GetComponentUnchecked<NameComponent>(e).Name=="Sky") &&
                !(ComponentManager::HasComponent<MeshComponent>(e) &&
                  ComponentManager::GetComponentUnchecked<MeshComponent>(e).IsEnvironment);
        }
        // Match the renderable's geometry, not the optional editable/debug AABB component.
        bool MayReach(EntityID e,const Probe& p,FXMMATRIX world)
        {
            XMFLOAT3 c{}, h{};
            bool found=false;
            if(ComponentManager::HasComponent<StaticModelComponent>(e))
            {
                const auto* r=ModelManager::GetStaticModel(ComponentManager::GetComponentUnchecked<StaticModelComponent>(e).ModelId);
                if(r && r->GetMeshCount()) { c=r->GetAabbCenter(); h=r->GetAabbExtents(); found=true; }
            }
            if(!found && ComponentManager::HasComponent<MeshComponent>(e))
            {
                const auto& m=ComponentManager::GetComponentUnchecked<MeshComponent>(e);
                if(m.HasLocalBounds) { c=m.LocalBoundsCenter; h=m.LocalBoundsExtents; found=true; }
            }
            if(!found) return true;
            const Vec center=Transform({c.x,c.y,c.z},world,true);
            // |M|*h encloses even mirrored/sheared parent transforms. Project the finite rays against this box.
            XMFLOAT3 extent;
            XMStoreFloat3(&extent,XMVectorAdd(XMVectorAdd(XMVectorScale(XMVectorAbs(world.r[0]),h.x),
                                  XMVectorScale(XMVectorAbs(world.r[1]),h.y)),XMVectorScale(XMVectorAbs(world.r[2]),h.z)));
            Probe box=p; for(auto& o:box.origin) o=o-center;
            return BoxMask(box,{extent.x*1.00001+1.e-5,extent.y*1.00001+1.e-5,extent.z*1.00001+1.e-5},0)!=0;
        }
        bool HasSolidCollider(EntityID e)
        {
            if(!ComponentManager::HasComponent<PhysicsComponent>(e)) return false;
            const auto& pc=ComponentManager::GetComponentUnchecked<PhysicsComponent>(e);
            return pc.UsePhysics && !pc.IsTrigger;
        }
        bool TransparentWithoutCollider(EntityID e)
        {
            if(!ComponentManager::HasComponent<MaterialComponent>(e)) return false;
            const auto& m=ComponentManager::GetComponentUnchecked<MaterialComponent>(e);
            return (m.IsTransparent || m.AssetSurface!=MaterialSurface::Opaque || m.BaseColor.w<=0.f) && !HasSolidCollider(e);
        }
        unsigned SceneCover(const Probe& p)
        {
            unsigned covered=0;
            WorkBudget budget{};
            auto meshEntity=[&](EntityID e)
            {
                if(!budget.triangles || !Eligible(e) || TransparentWithoutCollider(e)) return;
                const auto& transform=ComponentManager::GetComponentUnchecked<TransformComponent>(e);
                const auto world=TransformMath::World(transform);
                if(!MayReach(e,p,world)) return;
                const auto src=GetColliderMeshSource(e);
                if(src.Meshes.empty()) return;
                XMVECTOR determinant;
                const auto inverse=XMMatrixInverse(&determinant,world);
                if(!(std::abs(XMVectorGetX(determinant))>1.e-20f)) return;
                const auto local=LocalProbe(p,inverse);
                for(const auto& mesh:src.Meshes)
                {
                    if(mesh.CpuVertices.empty()) continue;
                    if(mesh.RayRadius>0 && !IntersectsSphere(local,
                          {mesh.RayCenter.x,mesh.RayCenter.y,mesh.RayCenter.z},double(mesh.RayRadius)*1.00001+1.e-5))
                        continue;
                    covered=MeshMask(mesh,local,covered,budget);
                    if(covered==31u) break;
                }
            };
            for(auto e:ComponentManager::GetDenseEntities<StaticModelComponent>())
            {
                meshEntity(e);
                if(covered==31u) return covered;
            }
            for(auto e:ComponentManager::GetDenseEntities<MeshComponent>())
            {
                if(ComponentManager::HasComponent<StaticModelComponent>(e)) continue; // source above also tries primitives
                meshEntity(e);
                if(covered==31u) return covered;
            }
            // A static/kinematic Box collider is a real roof shape even without render geometry. Ignore
            // dynamic collider-only actors (e.g. the first-person player). Never treat an
            // approximate Mesh collider AABB as a roof. Unknown or GPU-only surfaces remain exposed.
            for(auto e:ComponentManager::GetDenseEntities<PhysicsComponent>())
            {
                const auto& physics=ComponentManager::GetComponentUnchecked<PhysicsComponent>(e);
                if(!physics.UsePhysics || physics.IsTrigger || physics.BodyType==PhysicsBodyType::Dynamic ||
                   physics.Shape!=PhysicsShape::Box || !Eligible(e)) continue;
                if(!GetColliderMeshSource(e).Meshes.empty()) continue; // preserve openings in the actual render surface
                const auto g=ComputeColliderGeometry(physics,ComponentManager::GetComponentUnchecked<TransformComponent>(e));
                auto inverse=XMMatrixTranslation(-g.Center.x,-g.Center.y,-g.Center.z) *
                             XMMatrixTranspose(XMMatrixRotationQuaternion(XMLoadFloat4(&g.Rotation)));
                covered=BoxMask(LocalProbe(p,inverse),{g.HalfExtent.x,g.HalfExtent.y,g.HalfExtent.z},covered);
                if(covered==31u) break;
            }
            return covered;
        }
    }
    float Update(State& s,double dt,double x,double y,double z,double units,double wx,double wz,std::uint64_t epoch)
    {
        return UpdateWith(s,dt,{x,y,z},units,wx,wz,epoch,SceneCover);
    }
}
