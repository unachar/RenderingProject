#include "pch.h"
#include "transformmath.h"
#include "transformsystem.h"
#include "componentmanager.h"
#include "world.h"
#include "scenehierarchy.h"

void TransformSystem::Update()
{
    SceneHierarchy::UpdateRuntime();
}
