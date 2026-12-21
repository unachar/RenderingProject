// The distant veil integrates the same advected bands as precipitation on the ground.
// No screen-space placement, noise clock, history, new textures or per-material pass.
#ifndef RP_WEATHER_RAIN_SHAFT_HLSLI
#define RP_WEATHER_RAIN_SHAFT_HLSLI
#include "WeatherBand.hlsli"

// Integral of the plateau + Hermite shoulder of WeatherRainBandWeight, relative to the
// pulse centre. Constant outside support. The two halves together contain 1.3*halfWidth.
float RainShaftPrimitive(float x, float2 shape)
{
    float dx = x - shape.y;
    float u = abs(dx);
    float rim = .70 * shape.x;
    float core = .30 * shape.x;
    float t = saturate((u - core) / rim);
    return sign(dx) * (min(u,core) + rim * t * (1 - t*t*(1-.5*t)));
}

float RainShaftBandIntegral(float a, float b, float fullSpan, uint2 identity)
{
    float lo = min(a,b), hi = max(a,b);
    int li = int(floor(lo+.5)), ri = int(floor(hi+.5));
    float2 left = WeatherRainBandShape(identity.y + asuint(li), identity.x);
    float span = hi-lo;
    float coarse = smoothstep(1.7,2.6,fullSpan);
    if (span < .0002)
    {
        float t = saturate((left.x - abs((lo+.5*span-li)-left.y))/(.70*left.x));
        return saturate(t*t*(3-2*t)*lerp(1,.26/left.x,coarse));
    }
    if (li == ri)
    {
        // Its integral is flat outside the compact support, linear inside the
        // plateau. Keep boundary rounding and partially covered receivers on
        // the original Hermite path. No sample grid or optical width changes.
        float x0 = (lo-li)-left.y, x1 = (hi-ri)-left.y;
        if (x0 > left.x + 2e-7 || x1 < -left.x - 2e-7) return 0;
        float core = .30*left.x;
        float area;
        [branch] if (x0 > -core && x1 < core) area = x1-x0;
        else area = RainShaftPrimitive(hi-ri,left)-RainShaftPrimitive(lo-li,left);
        return saturate(area*lerp(1,.26/left.x,coarse)/span);
    }

    float l = RainShaftPrimitive(lo-li,left);

    float2 right = WeatherRainBandShape(identity.y + asuint(ri),identity.x);
    float r = RainShaftPrimitive(hi-ri,right);
    // Very narrow fronts can put dozens of bands into this bin. A fixed area per
    // cell with its actual shaped CDF gives a continuous, monotone coarse prefix;
    // using a mean only for interior cells creates a pop at each cell boundary.
    float averagedMass = .338*(ri-li) + .26*(r/right.x-l/left.x);
    if (coarse>=1) return saturate(averagedMass/span);
    float mass = .65*(left.x+right.x) - l + r;
    int inside = ri-li-1;
    if (inside > 0) mass += 1.3*WeatherRainBandShape(identity.y+asuint(li+1),identity.x).x;
    if (inside > 1) mass += 1.3*WeatherRainBandShape(identity.y+asuint(ri-1),identity.x).x;
    return saturate(lerp(mass,averagedMass,coarse)/span);
}

float WeatherRainShaftDepth(float3 originM, float3 direction, float opaqueDistanceM,
                            float4 fieldA, float4 fieldB, uint2 bandId,
                            float2 layerY, float fallDriftM)
{
    float lo = 64, hi = 8000;
    float layerHeight = layerY.y-layerY.x;
    if (!(fieldA.w>0 && fieldA.z>0 && opaqueDistanceM>lo && layerHeight>0)) return 0;
    if (abs(direction.y)<1e-8)
    {
        if (originM.y<layerY.x || originM.y>=layerY.y) return 0;
    }
    else
    {
        float2 planes = (layerY-originM.y)/direction.y;
        lo = max(lo,min(planes.x,planes.y));
        hi = min(hi,max(planes.x,planes.y));
        if (hi<=lo) return 0;
    }

    if (lo>=opaqueDistanceM) return 0;
    float h0 = saturate((originM.y+lo*direction.y-layerY.x)/layerHeight);
    float h1 = saturate((originM.y+hi*direction.y-layerY.x)/layerHeight);
    // Ground phase includes a downwind fall lag. Remove it near the condensation
    // layer; don't introduce an unrelated independent moving texture for the shaft.
    float2 p0 = originM.xz+lo*direction.xz+fieldA.xy*(h0*fallDriftM);
    float2 p1 = originM.xz+hi*direction.xz+fieldA.xy*(h1*fallDriftM);
    float axial0 = fieldB.x + dot(p0,fieldA.xy)*(fieldA.z/3);
    float axial1 = fieldB.x + dot(p1,fieldA.xy)*(fieldA.z/3);
    float lowAxial = min(axial0,axial1)-.175, highAxial = max(axial0,axial1)+.175;
    int first = int(floor(lowAxial+.5)), last = int(floor(highAxial+.5));
    if (first == last)
    {
        float2 shape = WeatherRainBandShape(bandId.y+asuint(first),bandId.x);
        float2 local = float2(lowAxial,highAxial)-first-shape.y;
        if (local.x>=shape.x || local.y<=-shape.x) return 0;
    }

    // Stable quadrature. Do not use a frame-index jitter or integer ray-length-dependent
    // sample count; thin moving curtains otherwise visibly shimmer on the horizon.
    const int N = 16;
    float2 lineDir = p1-p0;
    float crossSpan = abs(dot(lineDir,float2(-fieldA.y,fieldA.x))*fieldA.z);
    float sum = 0;
    float prev = WeatherRainBandPhase(p0,fieldA,fieldB);
    bool prevValid = true;
    float u = 0;
    float nearSpan = min(.125,256.0/(hi-lo));
    [loop] for (int j=0;j<N;j++)
    {
        // Keep the grid independent of receiver depth. A moving foreground object
        // must only clip the last interval, never resample rain all the way to the eye.
        float v = j<2 ? (j+1)*.5*nearSpan : lerp(nearSpan,1.,(j-1)*(1.0/(N-2)));
        float start = lerp(lo,hi,u);
        if (start>=opaqueDistanceM) break;
        float stride = (hi-lo)*(v-u);
        float clipped = saturate((opaqueDistanceM-start)/stride);
        float w = .5*(u+v);
        float d = lerp(lo,hi,w), h = lerp(h0,h1,w);
        float nearWeight = 1;
        if (start < 224)
        {
            float2 x = (start-64+float2(0,stride*clipped))/160.;
            float2 t = saturate(x);
            float2 integral = t*t*t*(1-.5*t)+max(x-1,0);
            nearWeight = saturate((integral.y-integral.x)/max(1.e-6,x.y-x.x));
        }
        float envelope = nearWeight*(1-smoothstep(4800.,8000.,d))*(1-smoothstep(.80,1.,h));
        float lateralFilter = smoothstep(.45,2.4,crossSpan*(v-u));
        float resolved = 0;
        if (lateralFilter < 1)
        {
            if (!prevValid) prev = WeatherRainBandPhase(p0+u*lineDir,fieldA,fieldB);
            float next = WeatherRainBandPhase(p0+v*lineDir,fieldA,fieldB);
            // Transverse bands curve inside a bin. Split that chord once only where
            // phase curvature is resolvable; an axial view needs no midpoint work.
            float split = smoothstep(.26,.40,crossSpan*(v-u));
            if (split < 1)
                resolved = RainShaftBandIntegral(prev,lerp(prev,next,clipped),abs(next-prev),bandId);
            if (split > 0)
            {
                float mid = WeatherRainBandPhase(p0+w*lineDir,fieldA,fieldB);
                float a = min(2*clipped,1), b = max(2*clipped-1,0);
                float front = RainShaftBandIntegral(prev,lerp(prev,mid,a),abs(mid-prev),bandId)*a;
                float back = b>0 ? RainShaftBandIntegral(mid,lerp(mid,next,b),abs(next-mid),bandId)*b : 0;
                resolved = lerp(resolved,(front+back)/max(a+b,1e-8),split);
            }
            prev = next;
        }
        prevValid = lateralFilter < 1;
        if (lateralFilter > 0)
        {
            float a = lerp(axial0,axial1,u), fullStep = (axial1-axial0)*(v-u);
            float b = a+fullStep*clipped, span = abs(fullStep);
            float blurred = .25*RainShaftBandIntegral(a-.13757,b-.13757,span,bandId)
                          + .50*RainShaftBandIntegral(a,b,span,bandId)
                          + .25*RainShaftBandIntegral(a+.13757,b+.13757,span,bandId);
            resolved = lerp(resolved,blurred,lateralFilter);
        }
        sum += envelope*resolved*(stride*clipped);
        u = v;
    }
    return sum * (.00048 * saturate(fieldA.w));
}

float3 WeatherRainShaft(float3 hdr, float3 rayOriginRelativeM, float3 rayDirUnit,
                        float opaqueDistanceM, float4 fieldA, float4 fieldB, uint2 bandId,
                        float2 layerHeightsRelativeM, float3 rainInscatterHdr, float fallDriftM = 0)
{
    float tau = WeatherRainShaftDepth(rayOriginRelativeM,rayDirUnit,opaqueDistanceM,
                                      fieldA,fieldB,bandId,layerHeightsRelativeM,fallDriftM);
    if (tau<=0) return hdr;
    return lerp(max(rainInscatterHdr,0),hdr,exp(-tau));
}
#endif
