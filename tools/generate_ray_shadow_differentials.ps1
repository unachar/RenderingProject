param(
    [Parameter(Mandatory = $true)]
    [string]$Slangc
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root "shader/slang/RayShadowDifferentials.slang"
$output = Join-Path $root "shader/hlsl/RayShadowDifferentials.generated.hlsli"
$intermediate = Join-Path $root "build/obj/RayShadowDifferentials.slang.hlsl"
New-Item -ItemType Directory -Path (Split-Path $intermediate) -Force | Out-Null

& $Slangc $source -target hlsl -entry RayShadowDifferentialsExport -line-directive-mode none -o $intermediate
if ($LASTEXITCODE -ne 0) {
    throw "slangc failed ($LASTEXITCODE): $source"
}

$hlsl = [IO.File]::ReadAllText($intermediate)
$body = [regex]::Match($hlsl, '(?ms)^struct .*?(?=^\[numthreads\([^\r\n]+\)\]\r?\nvoid RayShadowDifferentialsExport\()')
$ray = [regex]::Match($body.Value, '(?m)^float3 (RayDepthDirection_\d+)\(')
$sigma = [regex]::Match($body.Value, '(?m)^float3 (SigmaPlaneCoefficients_\d+)\(')
if (!$body.Success -or !$ray.Success -or !$sigma.Success -or
    $body.Value -match 'register\(|RayShadowDifferentials(Input|Output)') {
    throw "Unexpected Slang HLSL output for RayShadowDifferentials"
}

$include = @"
// Generated from shader/slang/RayShadowDifferentials.slang. Do not edit.
#ifndef RAY_SHADOW_DIFFERENTIALS_INCLUDED
#define RAY_SHADOW_DIFFERENTIALS_INCLUDED

namespace RayShadowDifferentials
{
$($body.Value.TrimEnd())

float3 RayDirection(float4 farPoint, float4 depthRow)
{
    return $($ray.Groups[1].Value)(farPoint, depthRow);
}

float3 PlaneCoefficients(float4 frustum, float2 normalXY)
{
    return $($sigma.Groups[1].Value)(frustum, normalXY);
}
}
#endif
"@

$include = ($include -replace '\r?\n', "`r`n") + "`r`n"
if (!(Test-Path $output) -or [IO.File]::ReadAllText($output) -cne $include) {
    [IO.File]::WriteAllText($output, $include, [Text.UTF8Encoding]::new($false))
}
