# Dot-source this script to configure only the current PowerShell process.
$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path $PSScriptRoot -Parent
$DepsRoot = Join-Path $ProjectRoot '.deps'
$taskVswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$VsInstall = & $taskVswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $VsInstall) { throw 'Visual Studio C++ Build Tools were not found.' }
Import-Module (Join-Path $VsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $VsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
# Keep native build logs and Ninja's localized include-prefix detection consistent.
& chcp.com 65001 | Out-Null
$env:VSLANG = '1033'
$CMakeExe = Join-Path $VsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$NinjaExe = Join-Path $VsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$VcpkgExe = Join-Path $VsInstall 'VC\vcpkg\vcpkg.exe'
foreach ($taskExe in @($CMakeExe, $NinjaExe, $VcpkgExe)) {
    if (-not (Test-Path -LiteralPath $taskExe)) { throw "Missing tool: $taskExe" }
}
$env:VCPKG_ROOT = Join-Path $DepsRoot 'tools\vcpkg'
$env:VCPKG_DOWNLOADS = Join-Path $DepsRoot 'downloads'
$env:VCPKG_DEFAULT_BINARY_CACHE = Join-Path $DepsRoot 'binary-cache'
$env:X_VCPKG_REGISTRIES_CACHE = Join-Path $DepsRoot 'registries'
$env:VCPKG_CONCURRENCY = '16'
$env:CMAKE_BUILD_PARALLEL_LEVEL = '16'
$env:Path = "$(Split-Path $CMakeExe);$(Split-Path $NinjaExe);$env:Path"
$DepsTriplet = 'x64-windows-release'
$DepsPrefix = Join-Path $DepsRoot "installed\$DepsTriplet"
$MltPrefix = Join-Path $DepsRoot 'mlt'
if (Test-Path -LiteralPath "$DepsPrefix\bin") {
    $env:Path = "$MltPrefix\bin;$DepsPrefix\bin;$DepsPrefix\tools\ffmpeg;$env:Path"
    $env:CMAKE_PREFIX_PATH = "$MltPrefix;$DepsPrefix"
    $env:PKG_CONFIG_PATH = "$MltPrefix\lib\pkgconfig;$DepsPrefix\lib\pkgconfig;$DepsPrefix\share\pkgconfig"
    $env:QT_PLUGIN_PATH = "$DepsPrefix\Qt6\plugins"
    $env:MLT_REPOSITORY = "$MltPrefix\lib\mlt"
    $env:MLT_DATA = "$MltPrefix\share\mlt"
    $env:MLT_PROFILES_PATH = "$MltPrefix\share\mlt\profiles"
    $env:LOCALCUT_FFMPEG_BIN = "$DepsPrefix\tools\ffmpeg"
}
