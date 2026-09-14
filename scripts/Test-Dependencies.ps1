$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
function Invoke-Checked {
    param([string]$Executable, [string[]]$Arguments)
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable failed with exit code $LASTEXITCODE" }
}
$taskTestDir = "$DepsRoot\smoke"
New-Item -ItemType Directory -Path $taskTestDir -Force | Out-Null
$taskFfmpeg = "$DepsPrefix\tools\ffmpeg\ffmpeg.exe"
if (-not (Test-Path -LiteralPath $taskFfmpeg)) { throw 'Build dependencies first: development FFmpeg is missing.' }
Invoke-Checked $taskFfmpeg @('-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'color=c=red:s=320x180:r=30', '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=48000', '-t', '2', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', "$taskTestDir\fixture.mp4")
$taskConfigure = @('--fresh', '-S', "$ProjectRoot\tools\dependency-smoke", '-B', "$DepsRoot\build\smoke", '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$MltPrefix;$DepsPrefix",
    "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake", '-DVCPKG_MANIFEST_MODE=OFF',
    "-DVCPKG_INSTALLED_DIR=$DepsRoot\installed", "-DVCPKG_TARGET_TRIPLET=$DepsTriplet", "-DVCPKG_HOST_TRIPLET=$DepsTriplet",
    "-DVCPKG_OVERLAY_TRIPLETS=$ProjectRoot\dependencies\triplets", "-DSMOKE_MEDIA=$taskTestDir/fixture.mp4", "-DSMOKE_IMAGE=$taskTestDir/widget.png")
Invoke-Checked $CMakeExe $taskConfigure
Invoke-Checked $CMakeExe @('--build', "$DepsRoot\build\smoke")
Invoke-Checked (Join-Path (Split-Path $CMakeExe) 'ctest.exe') @('--test-dir', "$DepsRoot\build\smoke", '--output-on-failure')
foreach ($taskEncoder in @('h264_nvenc', 'hevc_nvenc', 'av1_nvenc')) {
    $taskDecoder = $taskEncoder.Replace('_nvenc', '_cuvid')
    Invoke-Checked $taskFfmpeg @('-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'color=c=red:s=1280x720:r=30', '-frames:v', '8', '-c:v', $taskEncoder, "$taskTestDir\$taskEncoder.mkv")
    Invoke-Checked $taskFfmpeg @('-hide_banner', '-loglevel', 'error', '-hwaccel', 'cuda', '-hwaccel_output_format', 'cuda', '-c:v', $taskDecoder, '-i', "$taskTestDir\$taskEncoder.mkv", '-f', 'null', 'NUL')
    Write-Host "PASS: $taskEncoder encode and CUDA hardware decode."
}
Invoke-Checked $taskFfmpeg @('-hide_banner', '-loglevel', 'error', '-c:v', 'libdav1d', '-i', "$taskTestDir\av1_nvenc.mkv", '-f', 'null', 'NUL')
Write-Host 'PASS: AV1 software decode through libdav1d.'

$taskProfile = @'
description=Dependency smoke 320x180
frame_rate_num=30
frame_rate_den=1
width=320
height=180
progressive=1
sample_aspect_num=1
sample_aspect_den=1
display_aspect_num=16
display_aspect_den=9
colorspace=709
'@
Set-Content -LiteralPath "$taskTestDir\profile" -Value $taskProfile -Encoding ascii
foreach ($taskMltEncoder in @('libx264', 'av1_nvenc')) {
    $taskMltOutput = "$taskTestDir\mlt-$taskMltEncoder.mkv"
    Invoke-Checked "$MltPrefix\bin\melt.exe" @('-silent', '-profile', "$taskTestDir\profile", "$taskTestDir\fixture.mp4", 'in=0', 'out=59',
        '-consumer', "avformat:$taskMltOutput", "vcodec=$taskMltEncoder", 'acodec=aac', 'pix_fmt=yuv420p', 'real_time=-4', 'threads=4')
    Invoke-Checked "$DepsRoot\build\smoke\dependency-smoke.exe" @($taskMltOutput, "$taskTestDir\mlt-$taskMltEncoder.png")
    Write-Host "PASS: MLT $taskMltEncoder + AAC export and decoded picture/audio verification."
}
