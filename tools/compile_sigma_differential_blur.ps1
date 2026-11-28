param(
    [Parameter(Mandatory = $true)]
    [string]$Dxc,
    [Parameter(Mandatory = $true)]
    [string]$NrdSdkRoot
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$shaders = Join-Path $NrdSdkRoot "Shaders"
$mathLib = Join-Path $NrdSdkRoot "Dependencies/MathLib"
$source = Join-Path $root "build/obj/SigmaDifferentialBlur.hlsl"
$output = Join-Path $root "shader/hlsl/build"

# Keep this check in sync with the runtime's shader ABI check.
$version = [IO.File]::ReadAllText((Join-Path $NrdSdkRoot "Include/NRD.h"))
$configuration = [IO.File]::ReadAllText((Join-Path $shaders "NRDConfig.hlsli"))
if ($version -notmatch '(?m)^#define NRD_VERSION_MAJOR\s+4\s*$' -or
    $version -notmatch '(?m)^#define NRD_VERSION_MINOR\s+17\s*$' -or
    $version -notmatch '(?m)^#define NRD_VERSION_BUILD\s+3\s*$' -or
    $configuration -notmatch '(?m)^#define NRD_NORMAL_ENCODING\s+2\s*$' -or
    $configuration -notmatch '(?m)^#define NRD_ROUGHNESS_ENCODING\s+1\s*$') {
    Write-Host "Using embedded SIGMA shaders for this NRD SDK configuration."
    return
}

New-Item -ItemType Directory -Path (Split-Path $source), $output -Force | Out-Null

function Replace-Expected([string]$Text, [string]$Pattern, [string]$Replacement, [int]$ExpectedCount) {
    if ([regex]::Matches($Text, $Pattern).Count -ne $ExpectedCount) {
        throw "The NRD SIGMA blur source has changed: $Pattern"
    }
    return [regex]::Replace($Text, $Pattern, $Replacement)
}

# Adapt the pinned SDK source in the build directory without modifying the SDK.
$shader = [IO.File]::ReadAllText((Join-Path $shaders "SIGMA_Blur.cs.hlsl"))
$shader = Replace-Expected $shader '#include "SIGMA_Common\.hlsli"' @'
#include "SIGMA_Common.hlsli"
#include "RayShadowDifferentials.generated.hlsli"

float SigmaTapPlane(float2 uv, float viewZ, float3 plane, float orthoDepth, bool perspective)
{
    return dot(float3(uv, 1.0), plane) * (perspective ? viewZ : 1.0) + orthoDepth * viewZ;
}
'@ 1
$shader = Replace-Expected $shader 'float3 Nv = Geometry::RotateVector\( gWorldToView, N \);' @'
float3 Nv = Geometry::RotateVector( gWorldToView, N );
    const bool perspective = gOrthoMode == 0.0;
    float3 plane = RayShadowDifferentials::PlaneCoefficients(gFrustum, Nv.xy);
    plane.z += perspective ? Nv.z : 0.0;
    plane *= perspective ? 1.0 : gOrthoMode;
    const float orthoDepth = perspective ? 0.0 : Nv.z;
'@ 1
$shader = Replace-Expected $shader 'float3 Xvs = Geometry::ReconstructViewPosition\( uv, gFrustum, zs, gOrthoMode \);\r?\n[ \t]*float NoX = dot\( Nv, Xvs \);' 'float NoX = SigmaTapPlane(uv, zs, plane, orthoDepth, perspective);' 1
$shader = Replace-Expected $shader '[ \t]*float3 Xvs = Geometry::ReconstructViewPosition\( uv, gFrustum, zs, gOrthoMode \);\r?\n' '' 1
$shader = Replace-Expected $shader 'float NoX = dot\( Nv, Xvs \);' 'float NoX = SigmaTapPlane(uv, zs, plane, orthoDepth, perspective);' 1
[IO.File]::WriteAllText($source, $shader, [Text.UTF8Encoding]::new($false))

foreach ($firstPass in 0, 1) {
    $blob = Join-Path $output "SigmaDifferentialBlur$firstPass.cso"
    & $Dxc -T cs_6_0 -E main -O3 -WX -all_resources_bound -I $shaders -I $mathLib -I (Join-Path $root "shader/hlsl") `
        -D NRD_INTERNAL -D TRANSLUCENCY=0 -D "FIRST_PASS=$firstPass" -Fo $blob $source
    if ($LASTEXITCODE -ne 0) {
        throw "DXC failed ($LASTEXITCODE): SIGMA blur FIRST_PASS=$firstPass"
    }
}
