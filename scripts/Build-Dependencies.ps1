param(
    [Parameter(Mandatory)][string]$FfmpegSource,
    [Parameter(Mandatory)][string]$MltSource,
    [switch]$SkipPackages
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
function Invoke-Checked {
    param([string]$Executable, [string[]]$Arguments)
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable failed with exit code $LASTEXITCODE" }
}
$FfmpegSource = (Resolve-Path -LiteralPath $FfmpegSource).Path
$MltSource = (Resolve-Path -LiteralPath $MltSource).Path
if ((Get-Content -LiteralPath "$FfmpegSource\RELEASE" -Raw).Trim() -ne '9.0.1') {
    throw 'This dependency recipe requires FFmpeg 9.0.1 source.'
}
foreach ($taskDir in @($DepsRoot, $env:VCPKG_DOWNLOADS, $env:VCPKG_DEFAULT_BINARY_CACHE, $env:X_VCPKG_REGISTRIES_CACHE, "$DepsRoot\logs", "$DepsRoot\sources", "$DepsRoot\overlay")) {
    New-Item -ItemType Directory -Path $taskDir -Force | Out-Null
}
$taskBaseline = (Get-Content "$ProjectRoot\dependencies\vcpkg.json" -Raw | ConvertFrom-Json).'builtin-baseline'
if (-not (Test-Path -LiteralPath "$env:VCPKG_ROOT\.git")) {
    Invoke-Checked git @('clone', '--filter=blob:none', '--no-checkout', 'https://github.com/microsoft/vcpkg.git', $env:VCPKG_ROOT)
    Invoke-Checked git @('-C', $env:VCPKG_ROOT, 'checkout', '--detach', $taskBaseline)
}
$taskActualCommit = & git -C $env:VCPKG_ROOT rev-parse HEAD
if ($taskActualCommit -ne $taskBaseline) { throw "Expected vcpkg commit $taskBaseline; found $taskActualCommit. Use a checkout of the pinned commit." }
# The CMake toolchain's DLL deployment step expects this executable inside its root.
Copy-Item -LiteralPath $VcpkgExe -Destination "$env:VCPKG_ROOT\vcpkg.exe" -Force
# Snapshot local source without modifying it. The archive digest participates in the package ABI.
$env:FFMPEG_SOURCE_ARCHIVE = "$DepsRoot\sources\ffmpeg-9.0.1.tar"
Invoke-Checked tar @('-cf', $env:FFMPEG_SOURCE_ARCHIVE, '-C', $FfmpegSource, '.')
$env:FFMPEG_SOURCE_SHA512 = (Get-FileHash -LiteralPath $env:FFMPEG_SOURCE_ARCHIVE -Algorithm SHA512).Hash.ToLowerInvariant()
foreach ($taskPort in @('ffmpeg', 'ffmpeg-bin2c')) {
    $taskOverlayPort = "$DepsRoot\overlay\$taskPort"
    New-Item -ItemType Directory -Path $taskOverlayPort -Force | Out-Null
    Copy-Item -Path "$env:VCPKG_ROOT\ports\$taskPort\*" -Destination $taskOverlayPort -Recurse -Force
    $taskRecipe = Get-Content -LiteralPath "$taskOverlayPort\portfile.cmake" -Raw
    $taskRecipe = $taskRecipe.Replace('vcpkg_from_github(', 'vcpkg_extract_source_archive(SOURCE_PATH')
    $taskRecipe = [regex]::Replace($taskRecipe, '(?m)^\s*(OUT_SOURCE_PATH SOURCE_PATH|REPO ffmpeg/ffmpeg|REF "n\$\{VERSION\}"|SHA512 [a-f0-9]+|HEAD_REF master)\s*\r?\n', '')
    $taskRecipe = $taskRecipe.Replace('vcpkg_extract_source_archive(SOURCE_PATH', 'vcpkg_extract_source_archive(SOURCE_PATH' + "`n" + '    ARCHIVE "$ENV{FFMPEG_SOURCE_ARCHIVE}"' + "`n" + '    NO_REMOVE_ONE_LEVEL')
    Set-Content -LiteralPath "$taskOverlayPort\portfile.cmake" -Value $taskRecipe -Encoding utf8
}
$taskLocalConfig = @{ FfmpegSource = $FfmpegSource; MltSource = $MltSource; FfmpegSourceSha512 = $env:FFMPEG_SOURCE_SHA512; VcpkgCommit = $taskBaseline }
$taskLocalConfig | ConvertTo-Json | Set-Content "$DepsRoot\local-config.json" -Encoding utf8
if (-not $SkipPackages) {
    Invoke-Checked $VcpkgExe @('install', "--vcpkg-root=$env:VCPKG_ROOT", "--x-manifest-root=$ProjectRoot\dependencies", "--x-install-root=$DepsRoot\installed", "--overlay-ports=$DepsRoot\overlay", "--overlay-triplets=$ProjectRoot\dependencies\triplets", "--triplet=$DepsTriplet", "--host-triplet=$DepsTriplet", '--disable-metrics')
}
$taskMltBuildSource = "$DepsRoot\sources\mlt"
New-Item -ItemType Directory -Path $taskMltBuildSource -Force | Out-Null
Copy-Item -Path "$MltSource\*" -Destination $taskMltBuildSource -Recurse -Force
foreach ($taskMltPatchName in @('mlt-7.40-ffmpeg9-msvc.patch', 'mlt-7.40-aac-planar-tail.patch', 'mlt-7.40-decode-diagnostic.patch', 'mlt-7.40-preview-startup.patch', 'mlt-7.40-cuda-primary-context.patch')) {
    $taskMltPatch = "$ProjectRoot\dependencies\patches\$taskMltPatchName"
    Invoke-Checked git @('-C', $taskMltBuildSource, 'apply', '--check', $taskMltPatch)
    Invoke-Checked git @('-C', $taskMltBuildSource, 'apply', $taskMltPatch)
}
$taskModules = @('DECKLINK','FREI0R','GDK','GLAXNIMATE_QT6','JACKRACK','MOVIT','NDI','OLDFILM','OPENCV','OPENFX','PLUSGPL','RTAUDIO','RUBBERBAND','RNNOISE','SDL1','SOX','SPATIALAUDIO','VIDSTAB','VORBIS','XINE')
$taskMltArgs = @('-S', $taskMltBuildSource, '-B', "$DepsRoot\build\mlt-local", '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_INSTALL_PREFIX=$MltPrefix", "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake", '-DVCPKG_MANIFEST_MODE=OFF', "-DVCPKG_INSTALLED_DIR=$DepsRoot\installed", "-DVCPKG_TARGET_TRIPLET=$DepsTriplet", "-DVCPKG_HOST_TRIPLET=$DepsTriplet", "-DVCPKG_OVERLAY_TRIPLETS=$ProjectRoot\dependencies\triplets", '-DWINDOWS_DEPLOY=OFF', '-DBUILD_TESTING=OFF', '-DBUILD_DOCS=OFF', '-DCLANG_FORMAT=OFF', '-DUSE_AVDEVICE=OFF', '-DMOD_AVFORMAT=ON', '-DMOD_QT6=ON', '-DMOD_XML=ON', '-DMOD_SDL2=ON', '-DMOD_RESAMPLE=ON', '-DMOD_PLUS=ON', '-DMOD_NORMALIZE=ON')
foreach ($taskModule in $taskModules) { $taskMltArgs += "-DMOD_$taskModule=OFF" }
$taskMltArgs += @('--fresh', '-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /utf-8', '-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /utf-8')
Invoke-Checked $CMakeExe $taskMltArgs
Invoke-Checked $CMakeExe @('--build', "$DepsRoot\build\mlt-local", '--parallel', '16')
Invoke-Checked $CMakeExe @('--install', "$DepsRoot\build\mlt-local")
& "$PSScriptRoot\Set-RelocatableMlt.ps1" -Prefix $MltPrefix
Write-Host 'Dependencies installed. Dot-source scripts/Enter-Dev.ps1 to use them.'
