#define CLOUD_SUN_VOLUME_REGISTER t37
#include "CloudCommon.hlsli"

CloudOutput main(PSInputPostProcess input)
{
    return MarchCloud(input.TexCoord, input.Position.xy, true);
}
