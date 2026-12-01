param(
    [string]$SdkDir = "",
    [string]$IncludeDir = "",
    [string]$LibDir = "",
    [string]$PlatformToolset = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$rustDir = Join-Path $root "rust_core"
$slnPath = Join-Path $root "cpp_addin\ReadKiCad.sln"

$msbuild = $null
$vsMajor = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $candidate = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
    if (-not [string]::IsNullOrWhiteSpace($candidate)) {
        $msbuild = $candidate
    }
    $verStr = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -property installationVersion | Select-Object -First 1
    if ($verStr -match '^(\d+)\.') {
        $vsMajor = [int]$Matches[1]
    }
}

if ([string]::IsNullOrWhiteSpace($msbuild) -or -not (Test-Path $msbuild)) {
    $msbuild = "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
}
if (-not (Test-Path $msbuild)) {
    throw "MSBuild.exe が見つかりませんでした。Visual Studio 2022 / 2026 (C++ ビルドツール) を確認してください。"
}

if ([string]::IsNullOrWhiteSpace($PlatformToolset)) {
    switch ($vsMajor) {
        18 { $PlatformToolset = "v145" }
        17 { $PlatformToolset = "v143" }
        16 { $PlatformToolset = "v142" }
        default { $PlatformToolset = "v145" }
    }
}

if ([string]::IsNullOrWhiteSpace($SdkDir) -and -not [string]::IsNullOrWhiteSpace($env:NCVC_SDK_DIR)) {
    $SdkDir = $env:NCVC_SDK_DIR
}

Write-Host "=== Rust コアのビルド (Release) ==="
Push-Location $rustDir
try {
    cargo build --release
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
finally {
    Pop-Location
}

Write-Host "=== C++ アドイン DLL のビルド (Release|x64, Toolset: $PlatformToolset) ==="
$msbuildArgs = @(
    $slnPath,
    "/p:Configuration=Release",
    "/p:Platform=x64",
    "/p:PlatformToolset=$PlatformToolset",
    "/m"
)
if ([string]::IsNullOrWhiteSpace($SdkDir) -and -not [string]::IsNullOrWhiteSpace($env:NCVC_SDK_DIR)) {
    $SdkDir = $env:NCVC_SDK_DIR
}
if ([string]::IsNullOrWhiteSpace($IncludeDir) -and -not [string]::IsNullOrWhiteSpace($env:NCVC_SDK_INCLUDE_DIR)) {
    $IncludeDir = $env:NCVC_SDK_INCLUDE_DIR
}
if ([string]::IsNullOrWhiteSpace($LibDir) -and -not [string]::IsNullOrWhiteSpace($env:NCVC_SDK_LIB_DIR)) {
    $LibDir = $env:NCVC_SDK_LIB_DIR
}
if (-not [string]::IsNullOrWhiteSpace($SdkDir)) {
    $msbuildArgs += "/p:NCVC_SDK_DIR=$SdkDir"
}
if (-not [string]::IsNullOrWhiteSpace($IncludeDir)) {
    $msbuildArgs += "/p:NCVC_SDK_INCLUDE_DIR=$IncludeDir"
}
if (-not [string]::IsNullOrWhiteSpace($LibDir)) {
    $msbuildArgs += "/p:NCVC_SDK_LIB_DIR=$LibDir"
}
Write-Host "MSBuild Args: $($msbuildArgs -join ' ')"
& $msbuild @msbuildArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$dllPath = Join-Path $root "cpp_addin\x64\Release\ReadKiCad.dll"
Write-Host "完了: $dllPath"