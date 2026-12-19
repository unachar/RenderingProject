# vcxproj の DxcShader 項目を DXC でコンパイルする（config/msbuild/DxcProjectShaders.targets から呼ばれる）。
#
# マニフェストの 1 行 = 1 シェーダー：
#   ソースの絶対パス|ShaderType|エントリーポイント|シェーダーモデル（6_0 など）|HLSL のバージョン|定義（; 区切り）|出力名
#
# 増分ビルド：DXC の -MF で書き出した依存ファイル（.d）と、コマンドライン（.args）を出力ごとに保存し、
# .cso が無い、コマンドが変わった、依存するファイルのどれかが .cso より新しい、のいずれかのときだけコンパイルする。
param(
    [Parameter(Mandatory = $true)][string]$Dxc,
    [Parameter(Mandatory = $true)][string]$Manifest,
    [Parameter(Mandatory = $true)][string]$OutputDir,
    [Parameter(Mandatory = $true)][string]$DepDir,
    [int]$Jobs = 4
)

$ErrorActionPreference = 'Stop'

$stagePrefixes = @{
    Pixel    = 'ps'
    Vertex   = 'vs'
    Compute  = 'cs'
    Geometry = 'gs'
    Hull     = 'hs'
    Domain   = 'ds'
}

function Get-DependencyPaths([string]$depFile) {
    # 形式：「出力.cso: 依存1 \ 依存2 \ ...」（行末の \ で継続）。出力パスにはドライブの ':' が含まれる。
    $text = [IO.File]::ReadAllText($depFile) -replace '\\\r?\n', ' '
    $separator = $text.IndexOf('.cso:')
    if ($separator -lt 0) {
        return $null
    }
    $list = $text.Substring($separator + 5)
    return @($list -split '\s+' | Where-Object { $_ -ne '' })
}

function Test-ShaderStale($shader) {
    if (-not (Test-Path -LiteralPath $shader.Output) -or -not (Test-Path -LiteralPath $shader.DepFile) -or
        -not (Test-Path -LiteralPath $shader.ArgsFile)) {
        return $true
    }
    if ([IO.File]::ReadAllText($shader.ArgsFile) -ne $shader.Signature) {
        return $true
    }
    $outputTime = (Get-Item -LiteralPath $shader.Output).LastWriteTimeUtc
    $dependencies = Get-DependencyPaths $shader.DepFile
    if ($null -eq $dependencies -or $dependencies.Count -eq 0) {
        return $true
    }
    foreach ($dependency in $dependencies) {
        $path = if ([IO.Path]::IsPathRooted($dependency)) { $dependency } else { Join-Path $shader.WorkDir $dependency }
        if (-not (Test-Path -LiteralPath $path)) {
            return $true
        }
        if ((Get-Item -LiteralPath $path).LastWriteTimeUtc -gt $outputTime) {
            return $true
        }
    }
    return $false
}

New-Item -ItemType Directory -Force -Path $OutputDir, $DepDir | Out-Null
$dxcTime = (Get-Item -LiteralPath $Dxc).LastWriteTimeUtc.Ticks

$shaders = @()
foreach ($line in [IO.File]::ReadAllLines($Manifest)) {
    if ($line.Trim() -eq '') {
        continue
    }
    $fields = $line.Split('|')
    if ($fields.Count -lt 7) {
        throw "DxcShader manifest: malformed line '$line'"
    }
    $source, $stage, $entry, $model, $hlslVersion, $defines, $name = $fields[0..6]
    if (-not $stagePrefixes.ContainsKey($stage)) {
        throw "DxcShader: unsupported ShaderType '$stage' for $source"
    }
    $arguments = @('-nologo', '-T', "$($stagePrefixes[$stage])_$model", '-E', $entry, '-HV', $hlslVersion, '-O3')
    if ($fields.Count -gt 7 -and $fields[7].Trim() -ne '') {
        if ($fields[7].Trim() -ne 'true') {
            throw "DxcShader: StrictIEEE must be true or empty for $source"
        }
        $arguments += '-Gis'
    }
    foreach ($define in $defines.Split(';')) {
        if ($define.Trim() -ne '') {
            $arguments += @('-D', $define.Trim())
        }
    }
    $shaders += [pscustomobject]@{
        Source    = $source
        WorkDir   = Split-Path -Parent $source
        Output    = Join-Path $OutputDir "$name.cso"
        DepFile   = Join-Path $DepDir "$name.d"
        ArgsFile  = Join-Path $DepDir "$name.args"
        Arguments = $arguments
        # DXC を更新したときも作り直す。
        Signature = ($arguments -join ' ') + " dxc=$dxcTime"
    }
}

$stale = @($shaders | Where-Object { Test-ShaderStale $_ })
if ($stale.Count -eq 0) {
    Write-Host "DXC project shaders: $($shaders.Count) up to date"
    exit 0
}
Write-Host "DXC project shaders: compiling $($stale.Count) of $($shaders.Count) with $Jobs jobs"

$compile = {
    param($dxc, $shader)
    # PowerShell 5.1 の 2>&1 はネイティブの stderr を ErrorRecord に包んで行を崩すので、Process で直接起動する。
    function Invoke-Dxc([string[]]$arguments) {
        $quoted = $arguments | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } }
        $info = New-Object System.Diagnostics.ProcessStartInfo
        $info.FileName = $dxc
        $info.Arguments = $quoted -join ' '
        # 依存の基準を揃えるため、ソースのあるフォルダーで実行する（.d の相対パスはここが基準）。
        $info.WorkingDirectory = $shader.WorkDir
        $info.UseShellExecute = $false
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $info.CreateNoWindow = $true
        $process = [System.Diagnostics.Process]::Start($info)
        $errorText = $process.StandardError.ReadToEndAsync()
        $outputText = $process.StandardOutput.ReadToEnd()
        $process.WaitForExit()
        [pscustomobject]@{ Code = $process.ExitCode; Text = $outputText + $errorText.Result }
    }
    $result = Invoke-Dxc ($shader.Arguments + @('-Fo', $shader.Output, $shader.Source))
    if ($result.Code -eq 0) {
        # -MF は依存の一覧だけを書き、コンパイルはしない。
        $dependencies = Invoke-Dxc ($shader.Arguments + @('-Fo', $shader.Output, '-MF', $shader.DepFile, $shader.Source))
        $result = [pscustomobject]@{ Code = $dependencies.Code; Text = $result.Text + $dependencies.Text }
    }
    [pscustomobject]@{
        Shader = $shader
        Code   = $result.Code
        Output = $result.Text.Trim()
    }
}

$pool = [runspacefactory]::CreateRunspacePool(1, [Math]::Max(1, $Jobs))
$pool.Open()
$running = @()
foreach ($shader in $stale) {
    $instance = [powershell]::Create().AddScript($compile).AddArgument($Dxc).AddArgument($shader)
    $instance.RunspacePool = $pool
    $running += [pscustomobject]@{ Instance = $instance; Handle = $instance.BeginInvoke() }
}

$failures = 0
foreach ($job in $running) {
    $result = $job.Instance.EndInvoke($job.Handle)[0]
    $job.Instance.Dispose()
    $shader = $result.Shader
    $fileName = Split-Path -Leaf $shader.Source
    if ($result.Output -ne '') {
        # DXC（clang 形式）の「file:line:col: error: 文」を MSBuild が拾える「file(line,col): error DXC: 文」へ。
        foreach ($outputLine in ($result.Output -split '\r?\n')) {
            if ($outputLine -match '^(.+?):(\d+):(\d+): (error|warning): (.*)$') {
                $path = $Matches[1]
                if (-not [IO.Path]::IsPathRooted($path)) {
                    $path = Join-Path $shader.WorkDir $path
                }
                Write-Host ("{0}({1},{2}): {3} DXC: {4}" -f $path, $Matches[2], $Matches[3], $Matches[4], $Matches[5])
            }
            else {
                Write-Host $outputLine
            }
        }
    }
    if ($result.Code -eq 0) {
        [IO.File]::WriteAllText($shader.ArgsFile, $shader.Signature)
        Write-Host "  $fileName"
    }
    else {
        ++$failures
        # 次回のビルドで必ず作り直す。
        Remove-Item -LiteralPath $shader.ArgsFile -ErrorAction SilentlyContinue
        Write-Host "$($shader.Source): error DXC: compilation failed (exit $($result.Code))"
    }
}
$pool.Close()

if ($failures -gt 0) {
    Write-Host "DXC project shaders: $failures failed"
    exit 1
}
exit 0
