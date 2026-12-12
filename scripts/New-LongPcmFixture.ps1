param(
 [Parameter(Mandatory)][string]$Video,
 [Parameter(Mandatory)][string]$Directory
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$videoPath=(Resolve-Path -LiteralPath $Video).Path
$outputDir=[IO.Path]::GetFullPath($Directory)
if(Test-Path -LiteralPath $outputDir){throw "Fixture directory already exists: $outputDir"}
New-Item -ItemType Directory -Path $outputDir -ErrorAction Stop | Out-Null
$ffmpeg=Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffmpeg.exe'
$ffprobe=Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffprobe.exe'
function Write-Media([string[]]$Arguments){
 & $ffmpeg -nostdin -hide_banner -v error -n @Arguments
 if($LASTEXITCODE -ne 0){throw "Could not create $($Arguments[-1])"}
}
# Independent seeded left and right channels make a one-sample offset visible anywhere.
# Changing packet sizes at 8 minutes rules out inferring positions from a constant packet length.
$segments=@()
foreach($i in 0..1){
 $seeds=@(1701+2*$i;1702+2*$i)
 $size=@(997,1531)[$i]
 $segments+="anoisesrc=r=44100:d=480:a=0.12:seed=$($seeds[0])[l$i]"
 $segments+="anoisesrc=r=44100:d=480:a=0.12:seed=$($seeds[1])[r$i]"
 $segments+="[l$i][r$i]join=inputs=2:channel_layout=stereo,aformat=sample_fmts=s16,asetnsamples=n=$($size):p=0[s$i]"
}
$segments+='[s0][s1]concat=n=2:v=0:a=1'
$audio=Join-Path $outputDir 'audio.mka'
$muxed=Join-Path $outputDir 'video-pcm.mkv'
Write-Media @('-f','lavfi','-i',($segments -join ';'),'-c:a','pcm_s16le',$audio)
Write-Media @('-i',$videoPath,'-i',$audio,'-map','0:v:0','-map','1:a:0','-t','960','-c','copy','-avoid_negative_ts','disabled',$muxed)
$files=@()
foreach($path in @($audio,$muxed)){
 $meta=& $ffprobe -v error -show_format -show_streams -of json $path
 if($LASTEXITCODE -ne 0){throw "Could not probe $path"}
 $info=$meta|ConvertFrom-Json
 $stream=@($info.streams|Where-Object codec_type -eq 'audio')
 if($stream.Count -ne 1 -or $stream[0].codec_name -ne 'pcm_s16le' -or $stream[0].channels -ne 2 -or $stream[0].sample_rate -ne '44100' -or $stream[0].time_base -ne '1/1000' -or [math]::Abs([double]$stream[0].start_time) -gt .000001 -or [math]::Abs([double]$info.format.duration-960) -gt .05){throw "Unexpected PCM fixture metadata: $path"}
 if($path -eq $muxed){
  $v=@($info.streams|Where-Object codec_type -eq 'video')
  if($v.Count -ne 1 -or [double]$v[0].start_time -gt .05){throw 'Expected a continuous 16-minute video stream'}
  $tail=& $ffprobe -v error -select_streams v:0 -read_intervals '959%' -show_entries packet=pts_time -of csv=p=0 $path
  if($LASTEXITCODE -ne 0 -or -not @($tail|Where-Object {$_ -match '^\d+\.\d+' -and [double]$_ -ge 959}).Count){throw 'No video packet near the last second of the fixture'}
 }
 $sizes=& $ffprobe -v error -select_streams a:0 -read_intervals '0%1,485%487' -show_entries packet=size -of csv=p=0 $path
 if($LASTEXITCODE -ne 0 -or '3988' -notin $sizes -or '6124' -notin $sizes){throw 'Missing one of the two PCM packet sizes'}
 $files+=@{observedPacketBytes=@($sizes|Sort-Object -Unique);name=[IO.Path]::GetFileName($path);bytes=(Get-Item -LiteralPath $path).Length;sha256=(Get-FileHash -LiteralPath $path).Hash;streams=$info.streams;duration=$info.format.duration}
}
# Stream the sequential reference to disk; comparison reads only the windows it needs.
foreach($rate in @(44100,48000)){
 $ref=Join-Path $outputDir "reference-$rate.f32"
 Write-Media @('-i',$audio,'-map','0:a:0','-c:a','pcm_f32le','-ar',[string]$rate,'-ac','2','-f','f32le',$ref)
 if((Get-Item -LiteralPath $ref).Length -ne [long]960*$rate*2*4){throw 'Unexpected sequential reference length'}
 $digest=(Get-FileHash -LiteralPath $ref).Hash
 $proof=& $ffmpeg -nostdin -v error -i $muxed -map 0:a:0 -ar $rate -ac 2 -c:a pcm_f32le -f hash -hash sha256 -
 if($LASTEXITCODE -ne 0 -or $proof -ine ('SHA256='+$digest)){throw 'Sequential audio in the muxed fixture differs'}
 $files+=@{name=[IO.Path]::GetFileName($ref);bytes=(Get-Item -LiteralPath $ref).Length;sha256=$digest}
}
@{version=1;seconds=960;splitSeconds=480;packetSamples=@(997,1531);videoSource=$videoPath;files=$files} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $outputDir 'fixtures.json') -Encoding UTF8
