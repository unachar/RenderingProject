#include "pch.h"
#include "proceduralsystem.h"
#include "proceduralscene.h"
#include "geometrygraphruntime.h"
#include "world.h"

void ProceduralSystem::Update()
{
    ProceduralScene::UpdateMotion(World::GetDeltaTime());
    ProceduralScene::UpdateTerrainChunks();
    GeometryGraphRuntime::Update(World::GetDeltaTime());
}

void ProceduralSystem::Uninit()
{
    GeometryGraphRuntime::Shutdown(true);
    ProceduralScene::ShutdownTerrainChunks(true);
}
