#pragma once
#include "systembase.h"

class ProceduralSystem final : public SystemBase
{
  public:
    void Update() override;
    void Uninit() override;
};
