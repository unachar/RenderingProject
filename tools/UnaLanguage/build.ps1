<#
.SYNOPSIS
  UNA 言語サーバーと Visual Studio 拡張（VSIX）をビルドし、必要なら Visual Studio 2026 にインストールする。

.EXAMPLE
  .\tools\UnaLanguage\build.ps1            # ビルドだけ
  .\tools\UnaLanguage\build.ps1 -Install   # ビルドして VS 2026 にインストール（VS を閉じてから実行）
#>
param(
    [switch]$Install
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'

# Visual Studio 2026（バージョン 18）を探す
$vsPath = & $vswhere -version '[18.0,19.0)' -products * -latest -property installationPath
if (-not $vsPath) {
    throw 'Visual Studio 2026 が見つかりません。'
}
$msbuild = Join-Path $vsPath 'MSBuild\Current\Bin\MSBuild.exe'

Write-Host '== UNA 言語サーバーをビルド =='
& $msbuild (Join-Path $root 'Server\UnaLanguageServer.vcxproj') /p:Configuration=Release /p:Platform=x64 /m /nodeReuse:false /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw '言語サーバーのビルドに失敗しました。' }

Write-Host '== Visual Studio 拡張（VSIX）をビルド =='
& $msbuild (Join-Path $root 'Vsix\UnaLanguage.Vsix.csproj') /restore /p:Configuration=Release /nodeReuse:false /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'VSIX のビルドに失敗しました。' }

$vsix = Join-Path $root 'Vsix\bin\Release\net472\UnaLanguage.Vsix.vsix'
Write-Host "VSIX: $vsix"

if ($Install) {
    if (Get-Process devenv -ErrorAction SilentlyContinue) {
        throw 'Visual Studio が起動しています。すべて閉じてから -Install を実行してください。'
    }
    $instanceId = & $vswhere -version '[18.0,19.0)' -products * -latest -property instanceId
    $installer = Join-Path $vsPath 'Common7\IDE\VSIXInstaller.exe'
    Write-Host '== Visual Studio 2026 にインストール =='
    $process = Start-Process -FilePath $installer -ArgumentList @('/quiet', "/instanceIds:$instanceId", "`"$vsix`"") -Wait -PassThru
    if ($process.ExitCode -ne 0) { throw "VSIX のインストールに失敗しました（終了コード $($process.ExitCode)）。" }
    Write-Host 'インストールしました。'
}
