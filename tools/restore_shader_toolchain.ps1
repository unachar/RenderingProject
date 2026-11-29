$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root = Split-Path $PSScriptRoot -Parent
$packageRoot = Join-Path $root 'packages'
New-Item -ItemType Directory -Path $packageRoot -Force | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Assert-PackageFiles {
    param([string]$Directory, [string[]]$RequiredFiles)

    foreach ($file in $RequiredFiles) {
        if (!(Test-Path -LiteralPath (Join-Path $Directory $file) -PathType Leaf)) {
            throw "Expected package file missing: $Directory/$file"
        }
    }
}

function Install-ShaderPackage {
    param([string]$Name, [string]$Uri, [string[]]$RequiredFiles)

    $destination = [IO.Path]::GetFullPath((Join-Path $packageRoot $Name))
    if ((Split-Path -Parent $destination) -ne $packageRoot) {
        throw "Unexpected package directory: $destination"
    }
    if (Test-Path -LiteralPath $destination) {
        Assert-PackageFiles $destination $RequiredFiles
        Write-Host "$Name is ready."
        return
    }

    $staging = Join-Path $packageRoot ('.shader-toolchain-' + [guid]::NewGuid())
    New-Item -ItemType Directory -Path $staging | Out-Null
    $archive = Join-Path $staging 'package.zip'
    $extracted = Join-Path $staging 'extracted'
    try {
        Invoke-WebRequest -Uri $Uri -OutFile $archive -UseBasicParsing
        [IO.Compression.ZipFile]::ExtractToDirectory($archive, $extracted)
        Assert-PackageFiles $extracted $RequiredFiles
        [IO.Directory]::Move($extracted, $destination)
        Write-Host "$Name is ready."
    }
    finally {
        $resolvedStaging = (Resolve-Path -LiteralPath $staging).Path
        if ((Split-Path -Parent $resolvedStaging) -ne $packageRoot) {
            throw "Unexpected staging directory: $resolvedStaging"
        }
        Remove-Item -LiteralPath $resolvedStaging -Recurse
    }
}

[xml]$packages = Get-Content -LiteralPath (Join-Path $root 'packages.config')
foreach ($package in $packages.packages.package) {
    $id = $package.id.ToLowerInvariant()
    $version = $package.version
    $uri = "https://api.nuget.org/v3-flatcontainer/$id/$version/$id.$version.nupkg"
    switch ($package.id) {
        'Microsoft.Direct3D.D3D12' {
            Install-ShaderPackage "$($package.id).$version" $uri @(
                'build/native/Microsoft.Direct3D.D3D12.targets',
                'build/native/bin/x64/D3D12Core.dll'
            )
        }
        'Microsoft.Direct3D.DXC' {
            Install-ShaderPackage "$($package.id).$version" $uri @(
                'build/native/Microsoft.Direct3D.DXC.targets',
                'build/native/bin/x64/dxc.exe',
                'build/native/bin/x64/dxcompiler.dll',
                'build/native/include/hlsl/dx/linalg.h'
            )
        }
    }
}

[xml]$buildProps = Get-Content -LiteralPath (Join-Path $root 'config/msbuild/Directory.Build.props')
$slangVersion = $buildProps.Project.PropertyGroup.SlangVersion
$slangArchive = "slang-$slangVersion-windows-x86_64.zip"
Install-ShaderPackage "Slang.$slangVersion" "https://github.com/shader-slang/slang/releases/download/v$slangVersion/$slangArchive" @(
    'bin/slangc.exe',
    'bin/slang-compiler.dll'
)
