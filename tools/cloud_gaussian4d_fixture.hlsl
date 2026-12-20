#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#include "CloudMedium.hlsli"
RWStructuredBuffer<float4> Preview : register(u0);
static const uint Width = 400u, Height = 224u;

[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 2 * Width * Height) return;
    uint mode = id.x / (Width * Height);
    float2 uv = (float2(id.x % Width, (id.x / Width) % Height) + 0.5) / float2(Width,Height);
    float2 screen = 2 * uv - 1;
    float3 camera = float3(0, 780, -950);
    float3 forward = normalize(float3(0, 30, 0) - camera);
    float3 up = float3(0, forward.z, -forward.y);
    float3 ray = normalize(forward + float3(screen.x * 0.61, 0, 0) - screen.y * 0.345 * up);
    if (mode != 0)
    {
        // Top view: map orthographic pixels to ground xz.
        camera = float3(700 * screen.x, 200, 392 * screen.y);
        ray = float3(0, -1, 0);
    }
    float2 hit = CloudGaussianPath(camera, ray, CloudGaussianSpan(camera,ray,CloudTrace.x));
    float tau = hit.x * CloudShape.w;
    float transmission = exp(-tau);
    float opacity = tau < 1e-3 ? tau * (1-0.5*tau) : 1-transmission;
    // Diagnostic channels, not lit scene colour; both modes use identical projection.
    Preview[id.x] = float4(opacity, hit.x, hit.y, transmission);
}
