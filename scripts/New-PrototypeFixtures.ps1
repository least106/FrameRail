param([string]$RealSource)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$taskDir = "$DepsRoot\prototype"
New-Item -ItemType Directory -Path $taskDir -Force | Out-Null
$taskFfmpeg = "$DepsPrefix\tools\ffmpeg\ffmpeg.exe"
function Invoke-Fixture([string[]]$MediaArgs) {
    & $taskFfmpeg @MediaArgs
    if ($LASTEXITCODE -ne 0) { throw 'Fixture generation failed.' }
}
foreach ($taskSample in @(@('s1','red','440'), @('s2','blue','880'))) {
    $taskOutput = "$taskDir\$($taskSample[0]).mkv"
    if (Test-Path -LiteralPath $taskOutput) { continue }
    Invoke-Fixture @('-hide_banner','-v','error','-n','-f','lavfi','-i',"testsrc2=s=1920x1080:r=30,drawbox=x=0:y=0:w=iw:h=600:color=$($taskSample[1]):t=fill,drawbox=x=200:y=200:w=400:h=300:color=white:t=fill",'-f','lavfi','-i',"sine=frequency=$($taskSample[2]):sample_rate=48000",'-t','4','-c:v','libx264','-preset','fast','-crf','12','-pix_fmt','yuv420p','-color_primaries','bt709','-color_trc','bt709','-colorspace','bt709','-color_range','tv','-ac','2','-c:a','pcm_s16le',$taskOutput)
}
if (-not (Test-Path -LiteralPath "$taskDir\多音流 44k.mkv")) {
    Invoke-Fixture @('-hide_banner','-v','error','-n','-i',"$taskDir\s1.mkv",'-f','lavfi','-i','sine=frequency=990:sample_rate=44100','-t','2','-map','0:v:0','-map','0:a:0','-map','1:a:0','-c:v','copy','-c:a','pcm_s16le','-ac','2','-metadata:s:a:0','language=eng','-metadata:s:a:1','language=zho',"$taskDir\多音流 44k.mkv")
}
if (-not (Test-Path -LiteralPath "$taskDir\silent-video.mkv")) {
    Invoke-Fixture @('-hide_banner','-v','error','-n','-i',"$taskDir\s1.mkv",'-t','1','-map','0:v:0','-c','copy',"$taskDir\silent-video.mkv")
}
if (-not (Test-Path -LiteralPath "$taskDir\s3.wav")) {
    Invoke-Fixture @('-hide_banner','-v','error','-n','-f','lavfi','-i','sine=frequency=220:sample_rate=48000','-t','4','-ac','2','-c:a','pcm_s16le',"$taskDir\s3.wav")
}
if ($RealSource) {
    $taskSource = (Resolve-Path -LiteralPath $RealSource).Path
    foreach ($taskCut in @(@('real-a',60),@('real-b',180))) {
        $taskOutput = "$taskDir\$($taskCut[0]).mkv"
        if (Test-Path -LiteralPath $taskOutput) { continue }
        # Keyframe-aligned stream-copy samples retain the original coded media.
        # Their exact timestamp offsets/durations must be probed, not assumed.
        Invoke-Fixture @('-hide_banner','-v','error','-n','-ss',"$($taskCut[1])",'-i',$taskSource,'-t','6','-map','0:v:0','-map','0:a:0','-c','copy','-avoid_negative_ts','make_zero',$taskOutput)
    }
    if (-not (Test-Path -LiteralPath "$taskDir\real-audio.wav")) {
        Invoke-Fixture @('-hide_banner','-v','error','-n','-ss','240','-i',$taskSource,'-t','8','-map','0:a:0','-vn','-c:a','pcm_s16le',"$taskDir\real-audio.wav")
    }
}
