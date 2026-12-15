#define CLOUD_SUN_VOLUME_REGISTER t37
#include "CloudCommon.hlsli"

CloudOutput main(PSInputPostProcess input)
{
    CloudOutput output = MarchCloud(input.TexCoord, input.Position.xy, true);
    output.Color = CloudTargetColor(output.Color);
    return output;
}
