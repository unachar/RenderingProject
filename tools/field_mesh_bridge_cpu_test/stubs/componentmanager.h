// Only the fresh-entity checks used by the bridge; not an ECS implementation.
#pragma once
#include "primitivegeometry.h"
struct MeshComponent { int PrimitiveType = 0; bool VertexBuffer = false; };
struct Registry { static bool IsAlive(EntityID e) { return e != 0; } };
struct ComponentManager
{
    inline static MeshComponent mesh;
    template <class T> static bool HasComponent(EntityID e) { return e == 1; }
    template <class T> static T& GetComponentUnchecked(EntityID) { return mesh; }
};
