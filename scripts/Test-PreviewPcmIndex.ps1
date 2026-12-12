param([Parameter(Mandatory)][string]$TestRoot)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$session=Assert-IsolatedTestSession
$cfg=Get-Content -LiteralPath (Join-Path $TestRoot '.deps/preview-pcm-index.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$stage=(Resolve-Path -LiteralPath $cfg.snapshot).Path
$out=(New-Item -ItemType Directory -Path (Join-Path $TestRoot ".deps/preview-pcm-results/$env:FRAMERAI_TEST_JOB_ID")).FullName
$summary=[ordered]@{job=$env:FRAMERAI_TEST_JOB_ID;session=$session.Id;sid=$session.UserSid;protocol=$session.Protocol;status='running';cases=@()}
function Save-Summary { $summary|ConvertTo-Json -Depth 12|Set-Content -Encoding UTF8 -LiteralPath "$out/summary.json" }
function Get-Sha([string]$p){(Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash}
function Get-Median([double[]]$values){
 $sorted=@($values|Sort-Object)
 $lower=[int][Math]::Floor(($sorted.Count-1)/2)
 $upper=[int][Math]::Floor($sorted.Count/2)
 return ($sorted[$lower]+$sorted[$upper])/2
}
function Invoke-Child([string]$id,[string]$exe,[string[]]$values,[int]$seconds=180){
 $null=Assert-IsolatedTestSession
 $quoted=@(foreach($value in $values){if($value.Contains('"')){throw 'Quote in fixture or test argument'};'"'+$value+'"'})
 $p=Start-Process -FilePath $exe -ArgumentList $quoted -WorkingDirectory $TestRoot -NoNewWindow -PassThru -RedirectStandardOutput "$out/$id.out" -RedirectStandardError "$out/$id.err"
 try{
  [void]$p.Handle
  if(!$p.WaitForExit($seconds*1000)){$p.Kill();$p.WaitForExit();throw "$id exceeded $seconds seconds"}
  $p.WaitForExit()
  if($p.ExitCode -ne 0){throw "$id exited $($p.ExitCode). See $out/$id.err"}
 }finally{$p.Dispose()}
}
$prod=Join-Path $stage 'mlt/lib/mlt'
$env:Path="$stage/runtime;$stage/mlt/bin;$env:Path"
$env:MLT_DATA="$stage/mlt/share/mlt"
$env:MLT_PROFILES_PATH="$env:MLT_DATA/profiles"
$env:QT_PLUGIN_PATH="$stage/qt-plugins"
$env:LOCALCUT_FFMPEG_BIN="$stage/ffmpeg"
$env:SDL_AUDIODRIVER='dummy'
foreach($key in @('MLT_AVFORMAT_HWACCEL','LOCALCUT_DECODE_DIAGNOSTIC','LOCALCUT_PREVIEW_TIMING','LOCALCUT_SOURCE_SINGLE_PRODUCER','LOCALCUT_PREVIEW_PCM_INDEX','FRAMERAI_HEADER_TRACE')){
 [Environment]::SetEnvironmentVariable($key,$null,'Process')
}
function Invoke-Trial([string]$mode,[string]$arm,[string]$fixture,[string]$label=''){
 $id="$arm-$mode$label"
 $missing=$arm -eq 'missing'
 if($label -eq '-legacy'){$env:LOCALCUT_SOURCE_SINGLE_PRODUCER='0'}else{[Environment]::SetEnvironmentVariable('LOCALCUT_SOURCE_SINGLE_PRODUCER',$null,'Process')}
 if($arm -eq 'baseline'){$env:LOCALCUT_PREVIEW_PCM_INDEX='0'}else{[Environment]::SetEnvironmentVariable('LOCALCUT_PREVIEW_PCM_INDEX',$null,'Process')}
 $observer=$mode -in @('path','source-monitor','sparse-retry','timing','near-timing')
 $env:MLT_REPOSITORY=if($observer){"$stage/observed"}else{$prod}
 if($mode -in @('timing','near-timing')){[Environment]::SetEnvironmentVariable('FRAMERAI_HEADER_TRACE',$null,'Process')}else{$env:FRAMERAI_HEADER_TRACE='1'}
 $exe=if($missing){"$stage/stock/matroska-preview-benchmark.exe"}else{"$stage/bin/matroska-preview-benchmark.exe"}
 $expectedFf=if($missing){$cfg.stockAvformat}else{$cfg.avformat}
 $readerArm=if($arm -eq 'indexed'){'direct'}elseif($arm -eq 'group'){'candidate'}else{$arm}
 $report="$out/$id.json"
 Invoke-Child $id $exe @($mode,$readerArm,$cfg.continuous,$cfg.sparse,$cfg.continuousRefs,$cfg.sparseRefs,$fixture,$report) 600
 $r=Get-Content -LiteralPath $report -Raw -Encoding UTF8|ConvertFrom-Json
 if($r.status -ne 'passed' -or $r.context.session -ne $session.Id -or $r.arm -ne $readerArm -or
    (Get-Sha $r.avformat) -ne $expectedFf -or (Get-Sha $r.avPlugin) -ne $cfg.producer -or
    (Get-Sha $r.sdlPlugin) -ne $(if($observer){$cfg.observer}else{$cfg.sdl})){throw "Unexpected runtime or result for $id"}
 $summary.cases+=@{id=$id;status=$r.status;rows=@($r.measurements).Count;file=$report}
 Save-Summary
 Write-Output "$id passed"
 return
}
try{
 Save-Summary
 foreach($entry in $cfg.files){if((Get-Sha $entry.path) -ne $entry.sha256){throw "Snapshot changed: $($entry.path)"}}
 if(!$cfg.files -or (Get-Sha "$stage/stock/matroska-preview-benchmark.exe") -ne (Get-Sha "$stage/bin/matroska-preview-benchmark.exe")){throw 'Invalid stock-FFmpeg control'}
 $short="$out/short.mkv"
 $other="$out/short-ffv1.mkv"
 Invoke-Child 'make-short' "$stage/ffmpeg/ffmpeg.exe" @('-v','error','-nostdin','-i',$cfg.continuous,'-t','4','-map','0:v:0','-map','0:a:0','-c','copy','-avoid_negative_ts','disabled',$short)
 Invoke-Child 'make-ffv1' "$stage/ffmpeg/ffmpeg.exe" @('-v','error','-nostdin','-i',$short,'-t','3','-map','0:v:0','-map','0:a:0','-vf','scale=128:72,setsar=1','-c:v','ffv1','-c:a','copy','-avoid_negative_ts','disabled',$other)
 foreach($arm in @('baseline','candidate')){Invoke-Trial 'source-monitor' $arm $short}
 Invoke-Trial 'source-monitor' 'candidate' $short '-legacy'
 foreach($arm in @('baseline','candidate','missing')){Invoke-Trial 'adoption' $arm $short}
 Invoke-Trial 'unsupported' 'candidate' $other
 foreach($arm in @('indexed','group','baseline')){
  Invoke-Trial 'sparse-sweep' $arm $cfg.fullBlockGroup
  Invoke-Trial 'sparse-retry' $arm $cfg.fullBlockGroup
 }
 foreach($arm in @('baseline','candidate')){
  Invoke-Trial 'path' $arm $short
  Invoke-Trial 'fallback' $arm $cfg.shortBlockGroup
  Invoke-Trial 'offline-export' $arm $short
  $capture=Get-Content -LiteralPath "$out/$arm-adoption.json" -Raw -Encoding UTF8|ConvertFrom-Json
  $pictures=@($capture.measurements|Where-Object {$_.case -eq 'capture'}|ForEach-Object {$_.image})
  if($pictures.Count -ne 2){throw 'Missing source/program screenshots'}
  if($arm -eq 'baseline'){$referencePictures=$pictures}elseif(@(Compare-Object $referencePictures $pictures -SyncWindow 0).Count){throw 'Source/program screenshot changed'}
  $render="$out/$arm-offline-export.json.mkv"
  foreach($stream in @('v','a')){
   $hashfile="$out/$arm-$stream.sha256"
   $codec=if($stream -eq 'v'){'rawvideo'}else{'pcm_s16le'}
   Invoke-Child "$arm-decode-$stream" "$stage/ffmpeg/ffmpeg.exe" @('-nostdin','-v','error','-i',$render,'-map',"0:$stream",'-c',$codec,'-f','hash','-hash','sha256',$hashfile)
   $hash=(Get-Content -LiteralPath $hashfile -Raw).Trim()
   if($hash -notmatch '^SHA256=[0-9a-fA-F]{64}$'){throw 'Missing decoded stream hash'}
   if($arm -eq 'candidate' -and $hash -ne (Get-Content -LiteralPath "$out/baseline-$stream.sha256" -Raw).Trim()){throw "Exported $stream samples differ"}
  }
 }
 $rounds=1..6
 $summary['pairedRounds']=$rounds.Count
 foreach($round in $rounds){
  $arms=if($round%2 -eq 0){'candidate','baseline'}else{'baseline','candidate'}
  foreach($arm in $arms){
   Invoke-Trial 'timing' $arm $short "-$round"
   Invoke-Trial 'near-timing' $arm $short "-$round"
  }
 }
 $pairs=@('path','source-monitor')+@(foreach($round in $rounds){"timing-$round";"near-timing-$round"})
 foreach($kind in $pairs){
  $a=(Get-Content "$out/baseline-$kind.json" -Raw -Encoding UTF8|ConvertFrom-Json).measurements
  $b=(Get-Content "$out/candidate-$kind.json" -Raw -Encoding UTF8|ConvertFrom-Json).measurements
  if(@($a).Count -ne @($b).Count -or !@($a).Count){throw 'Missing paired monitor results'}
  for($i=0;$i -lt @($a).Count;++$i){
   if($a[$i].image -ne $b[$i].image -or $a[$i].frame -ne $b[$i].frame -or $a[$i].fixture -ne $b[$i].fixture -or
      $a[$i].rollingImage -ne $a[$i].image -or $b[$i].rollingImage -ne $b[$i].image -or
      $a[$i].rollingFrame -ne $a[$i].frame -or $b[$i].rollingFrame -ne $b[$i].frame){throw "Wrong painted target in $kind"}
  }
 }
 $summary['timings']=@()
 foreach($mode in @('timing','near-timing')){
  $daily=@{};$indexed=@{}
  foreach($round in $rounds){
   $daily[$round]=(Get-Content "$out/baseline-$mode-$round.json" -Raw -Encoding UTF8|ConvertFrom-Json).measurements
   $indexed[$round]=(Get-Content "$out/candidate-$mode-$round.json" -Raw -Encoding UTF8|ConvertFrom-Json).measurements
  }
  for($i=0;$i -lt @($daily[1]).Count;++$i){
   $entry=[ordered]@{fixture=$daily[1][$i].fixture;frame=$daily[1][$i].frame;monitor=$daily[1][$i].monitor}
   foreach($metric in @('releaseAudioMs','releasePaintMs','releaseRollingPaintMs')){
    $a=@(foreach($round in $rounds){$daily[$round][$i].$metric})
    $b=@(foreach($round in $rounds){$indexed[$round][$i].$metric})
    $delta=@(for($pair=0;$pair -lt $rounds.Count;++$pair){$b[$pair]-$a[$pair]})
    $entry[$metric]=@{regularMedian=(Get-Median $a);indexMedian=(Get-Median $b);
                      pairedDeltaMedian=(Get-Median $delta);indexFaster=@($delta|Where-Object {$_ -lt 0}).Count}
   }
   $summary.timings+=@($entry)
  }
 }
 $env:MLT_REPOSITORY=$prod
 [Environment]::SetEnvironmentVariable('FRAMERAI_HEADER_TRACE',$null,'Process')
 [Environment]::SetEnvironmentVariable('LOCALCUT_PREVIEW_PCM_INDEX',$null,'Process')
 $mediaConfig=Get-Content -LiteralPath (Join-Path $TestRoot '.deps/decode-config.json') -Raw -Encoding UTF8|ConvertFrom-Json
 $env:LOCALCUT_MP3_ENCODER=(Resolve-Path -LiteralPath $mediaConfig.mp3Encoder).Path
 foreach($test in @('source-pcm-tests','source-preview-tests','capture-tests','export-tests')){
  Invoke-Child $test "$stage/bin/$test.exe" @('-o',"$out/$test.txt,txt") 600
  $totals=Get-Content -LiteralPath "$out/$test.txt" | Select-String 'Totals: .*0 failed, 0 skipped'
  if(!$totals){throw "$test lacks a successful Qt summary"}
  $testResult=@{id=$test;status='passed';totals=$totals.Line.Trim()}
  if($test -eq 'source-pcm-tests'){
   $points=Get-Content -LiteralPath (Join-Path $TestRoot ".deps/pcm-start/$env:FRAMERAI_TEST_JOB_ID/measurements.json") -Raw -Encoding UTF8|ConvertFrom-Json
   if(@($points).Count -lt 1762 -or @($points|Where-Object {$_.passed -ne $true}).Count){throw 'PCM suite has missing or failed sample checks'}
   $testResult.points=$points.Count
  }
  $summary.cases+=$testResult
 }
 $summary.status='passed'
}catch{$summary.status='failed';$summary.error=$_.Exception.Message;throw}
finally{Save-Summary;Write-Output "Results: $out"}
