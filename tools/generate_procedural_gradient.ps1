# generate_procedural_gradient.ps1：Slang の自動微分で、プロシージャルテクスチャの値と勾配を返す HLSL を生成する。
# 入力：shader/slang/ProceduralTextureGradient.slang（shader/hlsl/ProceduralTexture.hlsli と noise.hlsl を取り込む）
# 出力：shader/hlsl/ProceduralTextureGradient.generated.hlsli（DXC でコンパイルする既存シェーダーが #include する）
# 使い方：「Render」フォルダーで、次のコマンドを実行する。ビルド時は MSBuild（Directory.Build.targets）が自動で呼ぶ。
#   powershell -ExecutionPolicy Bypass -File .\tools\generate_procedural_gradient.ps1
param(
    [string]$Slangc = ""
)
$ErrorActionPreference = "Stop"

$workspace = Split-Path $PSScriptRoot -Parent
if ($Slangc -eq "") {
    $Slangc = Join-Path $workspace "External\RTXNS\slang\bin\slangc.exe"
}
$source = Join-Path $workspace "shader\slang\ProceduralTextureGradient.slang"
$output = Join-Path $workspace "shader\hlsl\ProceduralTextureGradient.generated.hlsli"
$intermediate = Join-Path $workspace "build\obj\ProceduralTextureGradient.slang.hlsl"
New-Item -ItemType Directory -Path (Split-Path $intermediate) -Force | Out-Null

& $Slangc $source -target hlsl -entry ProceduralTextureGradientExport -stage compute `
    -line-directive-mode none -o $intermediate
if ($LASTEXITCODE -ne 0) {
    throw "slangc failed ($LASTEXITCODE): $source"
}

$lines = [System.IO.File]::ReadAllLines($intermediate)

# 1. Slang が付ける前置き（行列の並び・NVAPI・FXC の警告抑制）は、取り込む側の設定を変えないよう落とす。
$firstStruct = 0
while ($firstStruct -lt $lines.Count -and -not $lines[$firstStruct].StartsWith("struct ")) {
    $firstStruct++
}

# 2. HLSL を出力させるためだけのエントリーポイントと、そのリソース・構造体を落とす。
$body = New-Object System.Collections.Generic.List[string]
$skipBlock = $false
for ($index = $firstStruct; $index -lt $lines.Count; $index++) {
    $line = $lines[$index]
    if ($line -match '^struct ProceduralTextureGradientQuery_\d+$') {
        $skipBlock = $true
        continue
    }
    if ($skipBlock) {
        if ($line -eq "};") {
            $skipBlock = $false
        }
        continue
    }
    if ($line -match 'ProceduralTextureGradientExport(Input|Output)_\d+ : register') {
        continue
    }
    if ($line -match '^\[numthreads' -and $index + 1 -lt $lines.Count -and
        $lines[$index + 1] -match '^void ProceduralTextureGradientExport\(') {
        break # エントリーポイントは最後に出力される
    }
    $body.Add($line)
}
$bodyText = ($body -join "`r`n").TrimEnd()
if ($bodyText -match 'ProceduralTextureGradientExport') {
    throw "export entry point was not fully removed"
}

# 3. 生成された関数名と Parameters の構造体を見つける（Slang の名前の後ろに _数字 が付く）。
$function = [regex]::Match($bodyText, '(?m)^float3 (ProceduralTextureValueGradient_\d+)\((ProceduralTexture_Parameters_\d+) ')
if (-not $function.Success) {
    throw "ProceduralTextureValueGradient was not found in the Slang output"
}
$functionName = $function.Groups[1].Value
$structName = $function.Groups[2].Value
$structMatch = [regex]::Match($bodyText, "(?ms)^struct $structName\r?\n\{\r?\n(.*?)\r?\n\};")
if (-not $structMatch.Success) {
    throw "struct $structName was not found in the Slang output"
}
$assignments = New-Object System.Collections.Generic.List[string]
foreach ($fieldLine in ($structMatch.Groups[1].Value -split "\r?\n")) {
    $field = [regex]::Match($fieldLine, '^\s+\S+ ((\w+?)_\d+);$')
    if (-not $field.Success) {
        throw "unexpected field declaration: '$fieldLine'"
    }
    $assignments.Add("    converted.$($field.Groups[1].Value) = params.$($field.Groups[2].Value);")
}

$header = @"
// 生成ファイル。編集しないこと（tools/generate_procedural_gradient.ps1 が
// shader/slang/ProceduralTextureGradient.slang から Slang の前進モード自動微分で作る）。
// ProceduralTexture::ValueGradient(params, uv, footprint)：x = Scalar の値、yz = uv についての勾配。
// footprint は u・v それぞれの中心差分の半ステップで、導関数だけを同じ幅で帯域制限する。
#ifndef PROCEDURAL_TEXTURE_GRADIENT_GENERATED_HLSLI
#define PROCEDURAL_TEXTURE_GRADIENT_GENERATED_HLSLI

namespace ProceduralTextureGradientGenerated
{
"@

$adapter = @"

} // namespace ProceduralTextureGradientGenerated

namespace ProceduralTexture
{
float3 ValueGradient(Parameters params, float2 uv, float2 footprint)
{
    ProceduralTextureGradientGenerated::$structName converted;
$($assignments -join "`r`n")
    return ProceduralTextureGradientGenerated::$functionName(converted, uv, footprint);
}
} // namespace ProceduralTexture

#endif
"@

$text = ($header + "`r`n" + $bodyText + "`r`n" + $adapter + "`r`n") -replace "\r?\n", "`r`n"
$utf8 = New-Object System.Text.UTF8Encoding($false)
$previous = if (Test-Path $output) { [System.IO.File]::ReadAllText($output, $utf8) } else { "" }
if ($previous -ne $text) {
    [System.IO.File]::WriteAllText($output, $text, $utf8)
    Write-Host "Generated: $output"
}
else {
    # 内容が同じなら書き換えない（タイムスタンプが進むと、取り込むシェーダーが全て再コンパイルされる）
    Write-Host "Up to date: $output"
}
