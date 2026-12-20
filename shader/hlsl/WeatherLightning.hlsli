#ifndef RENDERING_PROJECT_WEATHER_LIGHTNING_INCLUDED
#define RENDERING_PROJECT_WEATHER_LIGHTNING_INCLUDED

struct WeatherLightningGpu
{
    float4 Bounds;    // camera-relative metres, radius
    float4 Signal;    // leader progress, return power, afterglow, active
    float4 Start[18]; // xyz in metres, w is channel arrival time (0..1)
    float4 End[18];
    float4 Style;     // core/halo width in metres, event serial, reserved
};

// Local HDR emission only; both trunk and glow stop at the first opaque surface.
// The analytic segment distance uses a finite projected interval; a segment
// parallel to the view ray ("end-on") does not require a 1/sin(angle) division.
// pixelConeRadius: positive = angular half-pixel (perspective), negative = minus
// half a pixel in metres (orthographic); 0 retains the physical channel widths.
float3 WeatherLightningRadiance(float3 originRelM, float3 rayDirUnit, float sceneDistanceM,
                                float pixelConeRadius, WeatherLightningGpu bolt)
{
    if (bolt.Signal.w <= 0 || bolt.Signal.x <= 0 || sceneDistanceM <= 0) return 0;
    const float3 centre = bolt.Bounds.xyz - originRelM;
    const float along = clamp(dot(centre,rayDirUnit),0,sceneDistanceM);
    const float3 closest = centre-along*rayDirUnit;
    // Include the pixel footprint for distant or very low-resolution views.
    const float bound = bolt.Bounds.w + 4*max(-pixelConeRadius,(max(along,0)+bolt.Bounds.w)*pixelConeRadius);
    if (dot(closest,closest)>bound*bound) return 0;

    float peak=0, glow=0;
    [loop]
    for (uint i=0; i<18; ++i)
    {
        const float4 start=bolt.Start[i], end=bolt.End[i];
        if (bolt.Signal.x<=start.w || end.w<=start.w) continue;
        const float uLeader=saturate((bolt.Signal.x-start.w)/(end.w-start.w));
        const float3 a=start.xyz-originRelM, v=(end.xyz-start.xyz)*uLeader;
        const float z0=dot(a,rayDirUnit), dz=dot(v,rayDirUnit), z1=z0+dz;
        // Reject wholly hidden channels before expanding their optical footprint.
        if (min(z0,z1)>=sceneDistanceM || max(z0,z1)<=0) continue;
        float lo=0, hi=1;
        if (min(z0,z1)<0 || max(z0,z1)>sceneDistanceM)
        {
            const float zNear=-z0/dz, zFar=(sceneDistanceM-z0)/dz;
            lo=saturate(min(zNear,zFar)); hi=saturate(max(zNear,zFar));
        }
        const float3 av=a-z0*rayDirUnit, vv=v-dz*rayDirUnit;
        const float u=clamp(-dot(av,vv)/max(dot(vv,vv),1.e-9),lo,hi);
        const float3 offset=av+u*vv;
        const float distSq=dot(offset,offset);
        const float forkWeight=i<9 ? 1. : (.60-.105*float((i-9u)%3u));
        const float core=bolt.Style.x*forkWeight;
        const float halo=bolt.Style.y*forkWeight;
        const float pixel=max(-pixelConeRadius,pixelConeRadius*max(0,z0+u*dz));
        const float pixel2=pixel*pixel;
        const float core2=core*core+pixel2, halo2=halo*halo+pixel2;
        if (distSq>16.*halo2) continue;
        // Preserve line energy as its Gaussian footprint grows past the pixel:
        // one-dimensional perpendicular coverage, not a distance-invariant flare.
        peak=max(peak,forkWeight*core*rsqrt(max(core2,1.e-8)) * exp2(-1.442695*distSq/max(core2,1.e-8)));
        glow=max(glow,forkWeight*halo*rsqrt(max(halo2,1.e-8)) * exp2(-1.442695*distSq/max(halo2,1.e-8)));
    }
    // MAX joins piecewise segments without bright dots at shared elbows.
    return float3(5.8,6.5,8.0)*peak*bolt.Signal.y +
           float3(.42,.56,.92)*glow*(bolt.Signal.z+.42*bolt.Signal.y);
}
#endif
