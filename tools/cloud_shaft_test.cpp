// Standalone: cl /std:c++20 /utf-8 /EHsc tools/cloud_shaft_test.cpp
#include "../source/rendering/cloud/cloudsettings.h"
#include <cassert>
#include <limits>

int main()
{
    CloudSettings cloud;
    cloud.Enabled = true;
    assert(cloud.EffectiveShaftContrast() == 1.0f);
    cloud.CastShadows = false;
    assert(cloud.EffectiveShaftContrast() == 0.0f); // Legacy shadow switch.
    cloud.ShaftsFollowShadows = false;
    cloud.ShaftContrast = 2.0f;
    cloud.Validate();
    assert(cloud.EffectiveShaftContrast() == 2.0f && !cloud.CastShadows);
    cloud.CastShadows = true;
    cloud.ShaftContrast = -1.0f;
    cloud.Validate();
    assert(cloud.EffectiveShaftContrast() == 0.0f && cloud.CastShadows);
    cloud.ShaftContrast = 10.0f;
    cloud.Validate();
    assert(cloud.EffectiveShaftContrast() == 4.0f);
    cloud.ShaftContrast = std::numeric_limits<float>::quiet_NaN();
    cloud.Validate();
    assert(cloud.EffectiveShaftContrast() == 1.0f);
}
