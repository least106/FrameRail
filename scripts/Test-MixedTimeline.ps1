param(
 [Parameter(Mandatory)][string]$TestRoot,
 [switch]$Stage,
 [switch]$CheckManifest,
 [switch]$ExportRegression,
 [switch]$PreviewColor,
 [switch]$Bt601Color,
 [switch]$SdrDisplay,
 [string]$DisplaySample,
 [switch]$ExportSourceChange,
 [switch]$MixedAssetChange,
 [switch]$InvalidRelocation,
 [switch]$CompressedAudioBoundary,
 [switch]$ReimportMp4,
 [switch]$ReimportMonitor,
 [switch]$MonitorStages,
 [switch]$MonitorStreamScope,
 [ValidateRange(0,12)][int]$CleanStreamPairs=0,
 [switch]$MonitorStall,
 [switch]$MonitorUiDelays,
 [ValidateRange(0,400)][int]$MonitorLoops=0,
 [string]$LoopQtPlugin,
 [string]$LoopQtCore,
 [switch]$MonitorThemeReplay,
 [switch]$MonitorColorModes,
 [switch]$MonitorLifecycle,
 [string]$QueueObserverRoot,
 [ValidateSet('zero','trim','fallback')][string]$MonitorMotion,
 [ValidateSet('baseline','candidate','offset')][string]$MonitorStreams,
 [ValidateSet('forward','reverse')][string]$MonitorOrder='reverse',
 [string]$MonitorReference,
 [string]$ReimportReference,
 [switch]$PrepareOnly,
 [string]$ColorProject,
 [string]$AudioTailReference,
 [string]$BaselineModule,
 [string]$CandidateModule,
 [string]$SdlObserver,
 [string]$Python,
 [string]$Mp3Encoder,
 [string]$BuildDirectory='.deps/build/prototype'
)
$ErrorActionPreference='Stop'
function Get-Sha([string]$path){(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash}
function Read-MixedManifest([string]$Path) {
 # Parse exactly the bytes that supply manifestHash, even if the active configuration is replaced later.
 $stream=[IO.File]::OpenRead($Path)
 try {
  $hash=(Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
  $stream.Position=0
  $reader=New-Object IO.StreamReader($stream)
  try {$config=$reader.ReadToEnd()|ConvertFrom-Json}finally{$reader.Dispose()}
 }finally{$stream.Dispose()}
 $directory=(Resolve-Path -LiteralPath $config.snapshot).Path
 if((Get-Sha "$directory/snapshot.json") -ne $hash){throw 'Active mixed timeline configuration does not match its snapshot.'}
 [pscustomobject]@{config=$config;hash=$hash;directory=$directory}
}
$colorSuite=$PreviewColor -or $Bt601Color
$mixedAssets=$MixedAssetChange -or $InvalidRelocation
$exportChange=$ExportSourceChange -or $mixedAssets -or $CompressedAudioBoundary
$exportChecks=$exportChange -or $ReimportMp4
if($SdrDisplay -and !($Stage -and $Bt601Color -and !$CandidateModule -and !$BaselineModule -and !$ColorProject -and !$ExportRegression)){
 throw 'Use -Stage -Bt601Color -SdrDisplay with the daily plugin'
}
if($DisplaySample -and !$SdrDisplay){throw 'DisplaySample requires -SdrDisplay'}
if($MonitorLifecycle -and !($Stage -and $ReimportMonitor)){throw 'MonitorLifecycle requires -Stage -ReimportMonitor'}
if($MonitorUiDelays -and !$CleanStreamPairs){throw 'MonitorUiDelays requires CleanStreamPairs'}
if($MonitorStall -and !$MonitorMotion){throw 'MonitorStall requires a motion snapshot'}
if($MonitorColorModes -and ($MonitorLoops -lt 3 -or $MonitorThemeReplay)){throw 'Display comparison requires at least three ordinary loops'}
if($MonitorThemeReplay -and $MonitorLoops -lt 3){throw 'MonitorThemeReplay requires at least 3 loops'}
if($LoopQtCore -and !$LoopQtPlugin){throw 'LoopQtCore requires LoopQtPlugin'}
if($LoopQtPlugin -and !$MonitorLoops){throw 'LoopQtPlugin requires MonitorLoops'}
if($MonitorStreamScope){
 if(!($Stage -and $ReimportMonitor -and $MonitorStages -and $MonitorMotion -eq 'trim' -and $SdlObserver -and $CandidateModule) -or
    $CleanStreamPairs -or $MonitorLoops -or $MonitorStreams -or $MonitorReference -or $MonitorStall -or $QueueObserverRoot){
  throw 'Stream scope requires separate trim projects, a candidate reader and an SDL observer'
 }
}elseif($MonitorLoops){
 if(!($Stage -and $ReimportMonitor -and $MonitorMotion -eq 'trim' -and $MonitorStages -and $SdlObserver) -or
    $CleanStreamPairs -or $MonitorUiDelays -or $MonitorReference -or $MonitorStreams -or $CandidateModule -or $MonitorStall -or $QueueObserverRoot){
  throw 'Loop requires fresh trim projects, daily reader and SDL observer'
 }
}elseif($CleanStreamPairs){
 if(!($Stage -and $ReimportMonitor -and $MonitorMotion -and $MonitorStages -and $CandidateModule -and $SdlObserver) -or
    $QueueObserverRoot -or $MonitorStreams -or $MonitorStall -or $MonitorReference){
  throw 'Clean pairs require fresh motion inputs, daily framework, candidate module and SDL observer only'
 }
}elseif($MonitorMotion -and ($MonitorStreams -notin 'baseline','candidate' -or $MonitorReference)){throw 'Motion runs require a baseline or candidate with fresh inputs'}
if($MonitorStreams -and !$QueueObserverRoot){throw 'Stream experiment requires queue timing'}
if($QueueObserverRoot -and !($Stage -and $ReimportMonitor -and $MonitorStages)){throw 'Queue observation requires -Stage -ReimportMonitor -MonitorStages'}
if(($MonitorReference -and !$ReimportMonitor) -or ($Stage -and $ReimportMonitor -and !$MonitorReference -and !$MonitorMotion)){throw 'Stage ReimportMonitor with the successful ReimportMp4 archive in MonitorReference'}
if(($ReimportReference -and !$ReimportMp4) -or ($Stage -and $ReimportMp4 -and !$ReimportReference)){throw 'Stage ReimportMp4 with the successful first-generation archive in ReimportReference'}
if($AudioTailReference -and !$CompressedAudioBoundary){throw 'AudioTailReference requires CompressedAudioBoundary'}
if($PrepareOnly -and !$CompressedAudioBoundary){throw 'PrepareOnly requires the compressed audio boundary suite'}
if(@(@($PreviewColor,$Bt601Color,$ExportSourceChange,$MixedAssetChange,$InvalidRelocation,$CompressedAudioBoundary,$ReimportMp4,$ReimportMonitor) | Where-Object {$_}).Count -gt 1){throw 'Select one suite'}
$mixedTimeline=!($colorSuite -or $exportChecks -or $ReimportMonitor)
$useSdlObserver=$mixedTimeline -or $ReimportMonitor
$needsMp3Encoder=$useSdlObserver -or $CompressedAudioBoundary -or $ReimportMp4
$suite=if($ReimportMonitor){'reimport-monitor'}elseif($ReimportMp4){'reimport-mp4'}elseif($CompressedAudioBoundary){'compressed-audio-boundary'}elseif($InvalidRelocation){'invalid-relocation'}elseif($MixedAssetChange){'mixed-asset-change'}elseif($ExportSourceChange){'export-source-change'}elseif($Bt601Color){'bt601-color'}elseif($PreviewColor){'preview-color'}else{'mixed-timeline'}
$configPath=Join-Path $TestRoot ".deps/$suite.json"
if($CheckManifest){
 if($Stage){throw 'Choose either staging or manifest verification.'}
 (Read-MixedManifest $configPath).hash
 return
}
if($Stage){
 . "$PSScriptRoot/Enter-Dev.ps1"
 $build=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
 $snapshot=(New-Item -ItemType Directory -Path (Join-Path $TestRoot (".deps/$suite-snapshots/"+[guid]::NewGuid().ToString('N')))).FullName
 $files=@{}
 function Copy-Bound([string]$src,[string]$relative){
  $dst=Join-Path $snapshot $relative
  [void][IO.Directory]::CreateDirectory((Split-Path -Parent $dst))
  Copy-Item -LiteralPath $src -Destination $dst
  $hash=Get-Sha $dst
  if($hash -ne (Get-Sha $src)){throw "Copy mismatch: $relative"}
  $files[$relative]=$hash
 }
 foreach($exe in @('mixed-timeline-check','localcut','verify-export')){Copy-Bound "$build/$exe.exe" "bin/$exe.exe"}
 if($ExportRegression -or $exportChecks){Copy-Bound "$build/export-tests.exe" 'bin/export-tests.exe'}
 if($mixedAssets){
  foreach($exe in @('still-image-tests','still-editor-tests')){Copy-Bound "$build/$exe.exe" "bin/$exe.exe"}
 }
 if($exportChecks){
  if($CompressedAudioBoundary -or $ReimportMp4){Copy-Bound "$build/source-pcm-tests.exe" 'bin/source-pcm-tests.exe'}
  if($ReimportMp4){
   Copy-Bound "$PSScriptRoot/Test-ReimportMp4.py" 'reimport.py'
   Copy-Bound "$PSScriptRoot/Test-CompressedAudioBoundary.py" 'boundary.py'
   $reference=(Resolve-Path -LiteralPath $ReimportReference).Path
   Copy-Bound "$reference/audit.json" 'inputs/audit.json'
   $audit=Get-Content -LiteralPath "$snapshot/inputs/audit.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if($audit.status -ne 'passed' -or $audit.exitCode -ne 0 -or !$audit.job){throw 'First-generation archive did not pass'}
   foreach($relative in @('compressed-media.json','mp3/exact.mp4','mp3/prefix.mp4','aac/exact.mp4','aac/prefix.mp4')){
    Copy-Bound (Join-Path $reference "fixture/$relative") "inputs/$relative"
    if($files["inputs/$relative"] -ne $audit.files."fixture/$relative"){throw "First-generation audit mismatch: $relative"}
   }
  }else{
   $checker=if($CompressedAudioBoundary){'Test-CompressedAudioBoundary.py'}elseif($mixedAssets){'Test-MixedAssetChange.py'}else{'Test-ExportSourceChange.py'}
   Copy-Bound "$PSScriptRoot/$checker" 'export-change.py'
  }
  foreach($name in @('test-project.json','s1.mkv','s2.mkv','s3.wav')){
   Copy-Bound "$TestRoot/.deps/prototype/$name" "regression/$name"
  }
 }
 if($ReimportMonitor){
  foreach($exe in @('source-preview-tests','source-pcm-tests')){Copy-Bound "$build/$exe.exe" "bin/$exe.exe"}
  Copy-Bound "$PSScriptRoot/Test-ReimportMonitor.py" 'monitor.py'
  if($MonitorMotion){
   Copy-Bound "$PSScriptRoot/Test-SpliceMotion.py" 'motion.py'
   [void][IO.Directory]::CreateDirectory("$snapshot/fixture")
   $marker=Join-Path $snapshot 'fixture/monitor-motion.txt'
   Set-Content -LiteralPath $marker -Value $MonitorMotion -Encoding ASCII
   $files['fixture/monitor-motion.txt']=Get-Sha $marker
   if($MonitorStreamScope){Copy-Bound "$PSScriptRoot/Test-StreamScope.py" 'scope.py'}
   if($CleanStreamPairs){
    $clean=Join-Path $snapshot 'fixture/monitor-clean.txt'
    Set-Content -LiteralPath $clean -Value $CleanStreamPairs -Encoding ASCII
    $files['fixture/monitor-clean.txt']=Get-Sha $clean
    if($MonitorUiDelays){
     $delay=Join-Path $snapshot 'fixture/monitor-ui-delays.txt'
     Set-Content -LiteralPath $delay -Value '350' -Encoding ASCII
     $files['fixture/monitor-ui-delays.txt']=Get-Sha $delay
    }
   }
   if($MonitorLoops){
    $loops=Join-Path $snapshot 'fixture/monitor-loops.txt'
    Set-Content -LiteralPath $loops -Value $MonitorLoops -Encoding ASCII
    $files['fixture/monitor-loops.txt']=Get-Sha $loops
    Copy-Bound "$PSScriptRoot/Test-SpliceLoop.py" 'loop.py'
    if($MonitorColorModes){
     $marker=Join-Path $snapshot 'fixture/monitor-color-modes.txt'
     Set-Content -LiteralPath $marker -Value 'original, png, split' -Encoding ASCII
     $files['fixture/monitor-color-modes.txt']=Get-Sha $marker
    }
    if($MonitorThemeReplay){
     $marker=Join-Path $snapshot 'fixture/monitor-theme-replay.txt'
     Set-Content -LiteralPath $marker -Value 'replay' -Encoding ASCII
     $files['fixture/monitor-theme-replay.txt']=Get-Sha $marker
    }
    if($LoopQtPlugin){
     Copy-Bound $LoopQtPlugin 'loop-qt/platforms/qwindows.dll'
     if($LoopQtCore){Copy-Bound $LoopQtCore 'loop-runtime/Qt6Core.dll'}
    }
   }
   if($MonitorStall){
    $stall=Join-Path $snapshot 'fixture/monitor-stall.txt'
    Set-Content -LiteralPath $stall -Value '75' -Encoding ASCII
    $files['fixture/monitor-stall.txt']=Get-Sha $stall
   }
  }else{
   $reference=(Resolve-Path -LiteralPath $MonitorReference).Path
   Copy-Bound "$reference/audit.json" 'reference-audit.json'
   $audit=Get-Content -LiteralPath "$snapshot/reference-audit.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if($audit.mode -ne 'ReimportMp4' -or $audit.status -ne 'passed' -or $audit.exitCode -ne 0){throw 'Need a successful ReimportMp4 archive'}
   $sources=@('reimport-media.json','inputs/mp3/exact.mp4','inputs/mp3/prefix.mp4','inputs/aac/exact.mp4','inputs/aac/prefix.mp4')
   foreach($splice in @('splice-a','splice-b')){
    foreach($name in @('project.json','program.s16le','program.f32le')){$sources+="$splice/$name"}
   }
   foreach($relative in $sources){
    $key="fixture/$relative"
    Copy-Bound (Join-Path $reference $key) $key
    if($files[$key] -ne $audit.files.$key){throw "Reimport archive mismatch: $relative"}
   }
  }
  if($QueueObserverRoot){
   Copy-Bound "$QueueObserverRoot/bin/mlt-7.dll" 'queue-bin/mlt-7.dll'
   $queueMarker=Join-Path $snapshot 'fixture/monitor-queue.txt'
   Set-Content -LiteralPath $queueMarker -Value 'Require second frame queue and source timings' -Encoding ASCII
   $files['fixture/monitor-queue.txt']=Get-Sha $queueMarker
  }
  if($MonitorStreams){
   $streamMarker=Join-Path $snapshot 'fixture/monitor-streams.txt'
   Set-Content -LiteralPath $streamMarker -Value $MonitorStreams -Encoding ASCII
   $files['fixture/monitor-streams.txt']=Get-Sha $streamMarker
   if($MonitorStreams -eq 'offset'){
    # Only change the staged project after authenticating the archived input.
    foreach($splice in @('splice-a','splice-b')){
     $key="fixture/$splice/project.json"
     $path=Join-Path $snapshot $key
     $project=Get-Content -LiteralPath $path -Raw -Encoding UTF8|ConvertFrom-Json
     if($project.timebase -ne 90000 -or $project.fpsNum -ne 30 -or $project.fpsDen -ne 1){throw 'Unexpected splice clock'}
     foreach($clip in $project.clips){
      $clip.link=[Guid]::Empty.ToString('B')
      if($clip.track -eq 0){$clip.sourceIn-=9000}
     }
     $project|ConvertTo-Json -Depth 30|Set-Content -LiteralPath $path -Encoding UTF8
     $files[$key]=Get-Sha $path
    }
   }
  }
  if($MonitorStages){
   $stageMarker=Join-Path $snapshot 'fixture/monitor-stages.txt'
   Set-Content -LiteralPath $stageMarker -Value 'Require both MLT frame reads' -Encoding ASCII
   $files['fixture/monitor-stages.txt']=Get-Sha $stageMarker
  }
  $orderPath=Join-Path $snapshot 'fixture/monitor-order.txt'
  Set-Content -LiteralPath $orderPath -Value $MonitorOrder -Encoding ASCII
  $files['fixture/monitor-order.txt']=Get-Sha $orderPath
  foreach($name in @('s1.mkv','s2.mkv')){Copy-Bound "$TestRoot/.deps/prototype/$name" "regression/$name"}
  if($MonitorLifecycle){Copy-Bound "$TestRoot/.deps/prototype/s3.wav" 'regression/s3.wav'}
  $multi=@(Get-ChildItem -LiteralPath "$TestRoot/.deps/prototype" -Filter '*44k.mkv' -File)
  if($multi.Count -ne 1){throw 'Missing unique multistream preview regression fixture'}
  Copy-Bound $multi[0].FullName "regression/$($multi[0].Name)"
 }
 if($AudioTailReference){
  $reference=(Resolve-Path -LiteralPath $AudioTailReference).Path
  foreach($relative in @('compressed-media.json','mp3/exact.mp4','mp3/prefix.mp4','aac/exact.mp4','aac/prefix.mp4')){
   Copy-Bound (Join-Path $reference $relative) "audio-tail-baseline/$relative"
  }
 }
 if($SdrDisplay){
  Copy-Bound "$PSScriptRoot/Test-SdrDisplay.py" 'sdr-display.py'
  if($DisplaySample){
   $sample=Get-Item -LiteralPath $DisplaySample -ErrorAction Stop
   if($sample.PSIsContainer -or $sample.Extension -ne '.mp4'){throw 'The display sample must be a local MP4'}
   # Only remux the opening seconds in the isolated session. Bind the selection
   # to this snapshot without duplicating a long private recording.
   $binding=Join-Path $snapshot 'sample.json'
   @{path=$sample.FullName;length=$sample.Length;mtime=$sample.LastWriteTimeUtc.Ticks.ToString()} |
     ConvertTo-Json |Set-Content -LiteralPath $binding -Encoding utf8
   $files['sample.json']=Get-Sha $binding
  }
  foreach($exe in @('capture-tests','source-preview-tests')){Copy-Bound "$build/$exe.exe" "bin/$exe.exe"}
 }elseif($colorSuite){
  $project=(Resolve-Path -LiteralPath $ColorProject).Path
  $fixture=Split-Path -Parent $project
  foreach($name in @('pcm.mkv','aac.mp4','bed.mp3')){Copy-Bound "$fixture/media/$name" "fixture/media/$name"}
  if(!$CandidateModule){$CandidateModule="$MltPrefix/lib/mlt/mltavformat.dll"}
  if($PreviewColor){
   Copy-Bound $project 'fixture/mixed.json'
   Copy-Bound "$build/decode-preview-benchmark.exe" 'bin/decode-preview-benchmark.exe'
   Copy-Bound "$fixture/range-15-112.mp4" 'fixture/previous.mp4'
   Copy-Bound "$PSScriptRoot/Test-PreviewColor.py" 'color.py'
  }else{
   Copy-Bound "$PSScriptRoot/Test-Bt601Color.py" 'bt601.py'
   Copy-Bound "$build/timeline-tests.exe" 'bin/timeline-tests.exe'
   Copy-Bound "$build/model-tests.exe" 'bin/model-tests.exe'
  }
  if($ExportRegression){
   foreach($exe in @('capture-tests','source-preview-tests','still-image-tests','still-editor-tests')){Copy-Bound "$build/$exe.exe" "bin/$exe.exe"}
  }
 }
 foreach($dll in Get-ChildItem "$DepsPrefix/bin" -File -Filter '*.dll'){Copy-Bound $dll.FullName "runtime/$($dll.Name)"}
 foreach($dll in Get-ChildItem "$MltPrefix/bin" -File -Filter '*.dll'){Copy-Bound $dll.FullName "mlt/bin/$($dll.Name)"}
 foreach($dll in Get-ChildItem "$MltPrefix/lib/mlt" -File -Filter '*.dll'){
  if($PreviewColor){
   if($dll.Name -eq 'mltavformat.dll'){
    Copy-Bound $BaselineModule "baseline/$($dll.Name)"
    Copy-Bound $CandidateModule "production/$($dll.Name)"
   }else{
    Copy-Bound $dll.FullName "baseline/$($dll.Name)"
    Copy-Bound $dll.FullName "production/$($dll.Name)"
   }
  }else{
   $useCandidate=($Bt601Color -or $CompressedAudioBoundary) -and $CandidateModule -and $dll.Name -eq 'mltavformat.dll'
   $useBaseline=$CleanStreamPairs -and $BaselineModule -and $dll.Name -eq 'mltavformat.dll'
   $module=if($useCandidate){$CandidateModule}elseif($useBaseline){$BaselineModule}else{$dll.FullName}
   Copy-Bound $module "production/$($dll.Name)"
   if($Bt601Color -and $BaselineModule){
    $legacy=if($dll.Name -eq 'mltavformat.dll'){$BaselineModule}else{$dll.FullName}
    Copy-Bound $legacy "legacy/$($dll.Name)"
   }
   if($useSdlObserver -and $dll.Name -ne 'mltsdl2.dll'){
    $observed=if($QueueObserverRoot -and $dll.Name -eq 'mltavformat.dll'){"$QueueObserverRoot/lib/mlt/mltavformat.dll"}
              elseif($MonitorStreamScope -and $BaselineModule -and $dll.Name -eq 'mltavformat.dll'){$BaselineModule}
              elseif($CleanStreamPairs){$module}else{$dll.FullName}
    Copy-Bound $observed "observed/$($dll.Name)"
    if($CleanStreamPairs -or $MonitorStreamScope){
     $selected=if($dll.Name -eq 'mltavformat.dll'){$CandidateModule}else{$dll.FullName}
     Copy-Bound $selected "selected/$($dll.Name)"
    }
   }
  }
 }
 if($PreviewColor){
  if($files['baseline/mltavformat.dll'] -eq $files['production/mltavformat.dll']){throw 'Color comparison requires distinct baseline and candidate modules'}
 }elseif($Bt601Color -and $BaselineModule){
  if($files['legacy/mltavformat.dll'] -eq $files['production/mltavformat.dll']){throw 'Missing metadata test requires a distinct legacy plugin'}
 }elseif($useSdlObserver){
  Copy-Bound (Resolve-Path -LiteralPath $SdlObserver).Path 'observed/mltsdl2.dll'
  if($CleanStreamPairs -or $MonitorStreamScope){
   Copy-Bound (Resolve-Path -LiteralPath $SdlObserver).Path 'selected/mltsdl2.dll'
   if($files['selected/mltavformat.dll'] -eq $files['observed/mltavformat.dll']){throw 'Identical clean readers'}
  }
  if($files['observed/mltsdl2.dll'] -eq $files['production/mltsdl2.dll']){throw 'Need the SDL pull observer'}
 }
 foreach($exe in @('ffmpeg','ffprobe')){Copy-Bound "$DepsPrefix/tools/ffmpeg/$exe.exe" "ffmpeg/$exe.exe"}
 foreach($tree in @(@("$MltPrefix/share/mlt",'mlt/data'),@("$DepsPrefix/Qt6/plugins",'qt-plugins'))){
  $src=(Resolve-Path -LiteralPath $tree[0]).Path
  foreach($item in Get-ChildItem -LiteralPath $src -Recurse -File){
   $relative=$item.FullName.Substring($src.Length+1).Replace('\','/')
   Copy-Bound $item.FullName ($tree[1]+'/'+$relative)
   if($LoopQtPlugin -and $tree[1] -eq 'qt-plugins' -and $relative -ne 'platforms/qwindows.dll'){
    Copy-Bound $item.FullName ('loop-qt/'+$relative)
   }
  }
 }
 Copy-Bound "$PSScriptRoot/Test-MixedTimeline.py" 'check.py'
 if((Get-Sha "$build/avformat-63.dll") -ne $files['runtime/avformat-63.dll']){throw 'Daily and staged FFmpeg differ'}
 $pythonPath=(Resolve-Path -LiteralPath $Python).Path
 $cfg=[ordered]@{snapshot=$snapshot;git=(& git -C $ProjectRoot rev-parse HEAD);python=$pythonPath;pythonHash=(Get-Sha $pythonPath);files=$files}
 if($needsMp3Encoder){
  $cfg.mp3Encoder=(Resolve-Path -LiteralPath $Mp3Encoder).Path
  $cfg.encoderHash=Get-Sha $cfg.mp3Encoder
 }
 $cfg|ConvertTo-Json -Depth 4|Set-Content "$snapshot/snapshot.json" -Encoding UTF8
 $tmp="$configPath.$([guid]::NewGuid().ToString('N')).tmp"
 Copy-Item -LiteralPath "$snapshot/snapshot.json" -Destination $tmp
 Move-Item -LiteralPath $tmp -Destination $configPath -Force
 Write-Output $snapshot
 return
}
. "$PSScriptRoot/Test-Session.ps1"
$session=Assert-IsolatedTestSession
$manifest=Read-MixedManifest $configPath
$cfg=$manifest.config
$s=$manifest.directory
$out=(New-Item -ItemType Directory -Path (Join-Path $TestRoot ".deps/$suite-results/$env:FRAMERAI_TEST_JOB_ID")).FullName
$summary=[ordered]@{job=$env:FRAMERAI_TEST_JOB_ID;session=$session.Id;sid=$session.UserSid;protocol=$session.Protocol;snapshot=$s;manifestHash=$manifest.hash;status='running';steps=@()}
function Save-Result {$summary|ConvertTo-Json -Depth 6|Set-Content -LiteralPath "$out/job.json" -Encoding UTF8}
function Run([string]$name,[string]$exe,[string[]]$values,[switch]$KeepResult,[string]$WorkingDirectory=$out,[int]$TimeoutSeconds=180){
 $null=Assert-IsolatedTestSession
 $quoted=@(foreach($v in $values){if($v.Contains('"')){throw 'Unexpected quote in test path'};'"'+$v+'"'})
 $p=Start-Process -FilePath $exe -ArgumentList $quoted -WorkingDirectory $WorkingDirectory -NoNewWindow -PassThru -RedirectStandardOutput "$out/$name.out" -RedirectStandardError "$out/$name.err"
 try{
  [void]$p.Handle
  if(!$p.WaitForExit(1000*$TimeoutSeconds)){$p.Kill();$p.WaitForExit();throw "$name timed out"}
  $p.WaitForExit();$exitCode=$p.ExitCode
 }finally{$p.Dispose()}
 $summary.steps+=@{name=$name;exitCode=$exitCode}
 Save-Result
 if($exitCode -ne 0 -and !$KeepResult){throw "$name exited $exitCode. See $out/$name.err"}
 Write-Output "$name exited $exitCode"
}
function Invoke-StreamScope([string]$fixture){
 $evidence=@{}
 try{
  foreach($variant in @('baseline','off','on')){
   $repo=if($variant -eq 'baseline'){'observed'}else{'selected'}
   $env:MLT_REPOSITORY="$s/$repo"
   $env:FRAMERAI_MIXED_PRODUCTION_MLT=$env:MLT_REPOSITORY
   [Environment]::SetEnvironmentVariable('LOCALCUT_PROGRAM_STREAMS',$null,'Process')
   if($variant -eq 'off'){$env:LOCALCUT_PROGRAM_STREAMS='0'}
   $dir=Join-Path $out "scope-$variant"
   Copy-Item -LiteralPath $fixture -Destination $dir -Recurse
   Run "scope-$variant" "$s/bin/mixed-timeline-check.exe" @($dir,'splice-scope')
   $test=Get-Content "$dir/splice-scope.json" -Raw -Encoding UTF8|ConvertFrom-Json
   $worker=Get-Content "$dir/scope-worker.json" -Raw -Encoding UTF8|ConvertFrom-Json
   foreach($proc in @($test,$worker)){
    if($proc.processContext.session -ne $session.Id -or !$proc.processContext.pid -or
       (Resolve-Path $proc.reader).Path -ne (Resolve-Path "$s/$repo/mltavformat.dll").Path){throw "Wrong scope module or session in $variant"}
   }
   if($test.status -ne 'passed' -or $worker.rc -ne 0 -or $worker.processContext.pid -eq $test.processContext.pid -or
      $test.disabled -ne ($variant -eq 'off') -or $test.logMode -ne 'format-counts'){throw "Wrong scope settings in $variant"}
   $expected=if($variant -eq 'on'){4}else{6}
   foreach($path in @('program','gain')){
    $row=$test.$path.'right.mp4'
    if($row.opens -ne $expected -or $row.probes -ne $expected -or $row.completed -ne $expected){throw "$variant $path expected $expected probes"}
   }
   foreach($path in @('source','sourceMuted','compat','compatMuted','sourceCapture','programCapture','export')){
    $counts=if($path -eq 'export'){$worker.fileOpens}else{$test.$path}
    $inputs=if($path -eq 'export'){@('left.mp4','right.mp4')}else{'right.mp4'}
    foreach($file in $inputs){
     $row=$counts.$file
     $key="$path/$file"
     if(!$row.opens -or $row.opens -ne $row.probes -or $row.probes -ne $row.completed){throw "Incomplete $variant $key trace"}
     if($variant -eq 'baseline'){$evidence[$key]=$row.opens}
     elseif($row.opens -ne $evidence[$key]){throw "$variant changed offline/source behavior in $key"}
    }
   }
  }
 }finally{
  $env:MLT_REPOSITORY="$s/production"
  $env:FRAMERAI_MIXED_PRODUCTION_MLT=$env:MLT_REPOSITORY
  [Environment]::SetEnvironmentVariable('LOCALCUT_PROGRAM_STREAMS',$null,'Process')
 }
 Run 'scope-compare' $cfg.python @('-B',"$s/scope.py",$out)
}
function Invoke-CleanStreamPairs([string]$fixture){
 $pairs=[int](Get-Content -LiteralPath "$fixture/monitor-clean.txt" -Raw)
 $initial=(Get-Content -LiteralPath "$fixture/monitor-order.txt" -Raw).Trim()
 $other=if($initial -eq 'reverse'){'forward'}else{'reverse'}
 $mode=(Get-Content -LiteralPath "$fixture/monitor-motion.txt" -Raw).Trim()
 if($pairs -lt 1 -or $pairs -gt 12 -or $cfg.files.PSObject.Properties['queue-bin/mlt-7.dll']){throw 'Invalid clean plan'}
 function Invoke-Reader([string]$label,[string]$variant,[string]$order,[string]$phase){
  $repo=if($variant -eq 'baseline'){'observed'}else{'selected'}
  $env:MLT_REPOSITORY="$s/$repo"
  $dir=Join-Path $out $label
  Copy-Item -LiteralPath $fixture -Destination $dir -Recurse
  Set-Content -LiteralPath "$dir/monitor-order.txt" -Value $order -Encoding ASCII
  Set-Content -LiteralPath "$dir/monitor-streams.txt" -Value $variant -Encoding ASCII
  Run $label "$s/bin/mixed-timeline-check.exe" @($dir,$phase) -TimeoutSeconds 300
  $record=Get-Content -LiteralPath "$dir/$phase.json" -Raw -Encoding UTF8|ConvertFrom-Json
  foreach($item in @(@($record.reader,"$repo/mltavformat.dll"),@($record.sdl,"$repo/mltsdl2.dll"),
                      @($record.framework,'mlt/bin/mlt-7.dll'),@($record.ffmpeg,'runtime/avformat-63.dll'))){
   if((Resolve-Path -LiteralPath $item[0]).Path -ne (Resolve-Path -LiteralPath "$s/$($item[1])").Path){throw "Unexpected module in $label"}
  }
  if($phase -eq 'splice-open-check'){
   if($record.logMode -ne 'format-counts'){throw 'Missing separate open check'}
   foreach($project in 'splice-a','splice-b'){
    $file=if($mode -ne 'fallback'){'right.mp4'}elseif($project -eq 'splice-a'){'multi.mp4'}else{'right.mov'}
    $expected=if($variant -eq 'candidate' -and $mode -ne 'fallback'){4}else{6}
    $windows=$record.cases.$project.runs
    $counts=$windows[0].fileOpens.$file
    if($windows.Count -ne 1 -or $windows[0].name -ne 'cold-before' -or $counts.opens -ne $expected -or
       $counts.probes -ne $expected -or $counts.completed -ne $expected){throw "Invalid $label $file opens/probes, expected $expected, see $dir"}
   }
  }elseif($phase -eq 'splice-monitor'){
   Run "$label-compare" $cfg.python @('-B',"$s/motion.py",'compare',$dir,"$s/fixture") -TimeoutSeconds 180 -KeepResult
  }
 }
 foreach($variant in 'baseline','candidate'){
  Invoke-Reader "opens-$variant" $variant $initial 'splice-open-check'
 }
 # Cross launch order with window order. Each reader goes first once per
 # window order in every four pairs. Never reuse a decoder between readers.
 for($i=0;$i -lt $pairs;$i++){
  $order=if($i%2){$other}else{$initial}
  $variants=if($i%4 -in 0,3){'baseline','candidate'}else{'candidate','baseline'}
  foreach($variant in $variants){
   Invoke-Reader "pair-$i-$variant" $variant $order 'splice-monitor'
  }
 }
 foreach($variant in 'baseline','candidate'){
  Invoke-Reader "stop-$variant" $variant $initial 'splice-monitor-stop'
 }
}
try{
 Save-Result
 foreach($f in $cfg.files.PSObject.Properties){if((Get-Sha (Join-Path $s $f.Name)) -ne $f.Value){throw "Changed snapshot file: $($f.Name)"}}
 if((Get-Sha $cfg.python) -ne $cfg.pythonHash){throw 'Test Python changed'}
 if($needsMp3Encoder -and (Get-Sha $cfg.mp3Encoder) -ne $cfg.encoderHash){throw 'Fixture encoder changed'}
 $env:Path="$s/runtime;$s/mlt/bin;$env:Path"
 $env:LOCALCUT_FFMPEG_BIN="$s/ffmpeg"
 if($needsMp3Encoder){$env:LOCALCUT_MP3_ENCODER=$cfg.mp3Encoder}
 $env:QT_PLUGIN_PATH="$s/qt-plugins";$env:MLT_DATA="$s/mlt/data";$env:MLT_PROFILES_PATH="$env:MLT_DATA/profiles"
 $env:FRAMERAI_MIXED_PRODUCTION_MLT="$s/production";$env:SDL_AUDIODRIVER='dummy';$env:FRAMERAI_HEADER_TRACE='1'
 foreach($key in @('LOCALCUT_PROGRAM_STREAMS','FRAMERAI_SCOPE_EXPORT','LOCALCUT_PREVIEW_PCM_INDEX','MLT_AVFORMAT_HWACCEL','LOCALCUT_DECODE_DIAGNOSTIC','LOCALCUT_PREVIEW_TIMING','LOCALCUT_SOURCE_SINGLE_PRODUCER','LOCALCUT_TEST_WORKER')){[Environment]::SetEnvironmentVariable($key,$null,'Process')}
 $env:PYTHONUTF8='1'
 if(!$mixedTimeline){[Environment]::SetEnvironmentVariable('FRAMERAI_HEADER_TRACE',$null,'Process')}
 if($CompressedAudioBoundary -and $cfg.files.PSObject.Properties['audio-tail-baseline/compressed-media.json']){
  $env:FRAMERAI_AUDIO_TAIL_BASELINE=Join-Path $s 'audio-tail-baseline'
 }else{
  [Environment]::SetEnvironmentVariable('FRAMERAI_AUDIO_TAIL_BASELINE',$null,'Process')
 }
 if($ReimportMonitor){
  $case=Join-Path $out 'fixture'
  Copy-Item -LiteralPath "$s/fixture" -Destination $case -Recurse
  $motion=$null -ne $cfg.files.PSObject.Properties['fixture/monitor-motion.txt']
  if($motion){
   $env:MLT_REPOSITORY="$s/production"
   Run 'motion-inputs' $cfg.python @('-B',"$s/motion.py",'prepare',$case,"$s/fixture")
   Run 'motion-project' "$s/bin/mixed-timeline-check.exe" @($case,'splice-motion-prepare')
   $prepared=Get-Content -LiteralPath "$case/splice-motion-prepare.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if((Resolve-Path -LiteralPath $prepared.reader).Path -ne (Resolve-Path -LiteralPath "$s/production/mltavformat.dll").Path){throw 'Unexpected reference reader'}
  }else{
   Copy-Item -LiteralPath "$s/reference-audit.json" -Destination "$case/reference-audit.json"
  }
  if($cfg.files.PSObject.Properties['scope.py']){
   Invoke-StreamScope $case
  }elseif($cfg.files.PSObject.Properties['fixture/monitor-loops.txt']){
   $rounds=[int](Get-Content "$case/monitor-loops.txt" -Raw)
   if($rounds -lt 1 -or $rounds -gt 400){throw 'Invalid loop count'}
   $env:MLT_REPOSITORY="$s/observed"
   $qpa="$s/qt-plugins/platforms"
   $normalQpa=$env:QT_QPA_PLATFORM_PLUGIN_PATH
   $normalPlugins=$env:QT_PLUGIN_PATH
   $normalPath=$env:Path
   $core="$s/runtime/Qt6Core.dll"
   try{
    if($cfg.files.PSObject.Properties['loop-qt/platforms/qwindows.dll']){$qpa="$s/loop-qt/platforms"}
    if($cfg.files.PSObject.Properties['loop-runtime/Qt6Core.dll']){
     $env:Path="$s/loop-runtime;$normalPath"
     $core="$s/loop-runtime/Qt6Core.dll"
    }
    $env:QT_PLUGIN_PATH=Split-Path -Parent $qpa
    $env:QT_QPA_PLATFORM_PLUGIN_PATH=$qpa
    Run 'splice-loop' "$s/bin/mixed-timeline-check.exe" @($case,'splice-loop') -TimeoutSeconds (90+4*$rounds)
   }finally{
    $env:QT_QPA_PLATFORM_PLUGIN_PATH=$normalQpa
    $env:QT_PLUGIN_PATH=$normalPlugins
    $env:Path=$normalPath
   }
   $record=Get-Content "$case/splice-loop.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if($record.processContext.session -ne $session.Id -or $record.roundsPerProject -ne $rounds){throw 'Unexpected loop identity'}
   foreach($pair in @(@($record.qtCore,$core),@($record.qpa,"$qpa/qwindows.dll"),@($record.reader,"$s/observed/mltavformat.dll"),
       @($record.sdl,"$s/observed/mltsdl2.dll"),@($record.framework,"$s/mlt/bin/mlt-7.dll"),@($record.ffmpeg,"$s/runtime/avformat-63.dll"))){
    if((Resolve-Path $pair[0]).Path -ne (Resolve-Path $pair[1]).Path){throw "Unexpected loop module $($pair[0])"}
   }
   Run 'loop-compare' $cfg.python @('-B',"$s/loop.py",$case,$rounds) -TimeoutSeconds 240 -KeepResult
  }elseif($cfg.files.PSObject.Properties['fixture/monitor-clean.txt']){
   Invoke-CleanStreamPairs $case
  }else{
   $env:MLT_REPOSITORY="$s/observed"
   $queueTrace=$null -ne $cfg.files.PSObject.Properties['fixture/monitor-queue.txt']
   $normalPath=$env:Path
   try{
    if($queueTrace){$env:Path="$s/queue-bin;$normalPath"}
    Run 'monitor' "$s/bin/mixed-timeline-check.exe" @($case,'splice-monitor') -TimeoutSeconds 300 -KeepResult
   }finally{$env:Path=$normalPath}
   if($summary.steps[-1].exitCode -eq 0){
    $record=Get-Content -LiteralPath "$case/splice-monitor.json" -Raw -Encoding UTF8|ConvertFrom-Json
    if($queueTrace -and (Resolve-Path -LiteralPath $record.framework).Path -ne (Resolve-Path -LiteralPath "$s/queue-bin/mlt-7.dll").Path){throw 'Queue observer framework not loaded'}
    foreach($pair in @(@($record.reader,"$s/observed/mltavformat.dll"),@($record.sdl,"$s/observed/mltsdl2.dll"),@($record.ffmpeg,"$s/runtime/avformat-63.dll"))){
     if((Resolve-Path -LiteralPath $pair[0]).Path -ne (Resolve-Path -LiteralPath $pair[1]).Path){throw "Unexpected loaded module: $($pair[0])"}
    }
    $compareArgs=if($motion){@('-B',"$s/motion.py",'compare',$case,"$s/fixture")}else{@('-B',"$s/monitor.py",$case,"$s/fixture/monitor-order.txt")}
    Run 'compare' $cfg.python $compareArgs -TimeoutSeconds 180 -KeepResult
    if($cfg.files.PSObject.Properties['fixture/monitor-streams.txt']){
     try{
      $env:Path="$s/queue-bin;$normalPath"
      Run 'observed-stop' "$s/bin/mixed-timeline-check.exe" @($case,'splice-monitor-stop') -TimeoutSeconds 120
     }finally{$env:Path=$normalPath}
     $stop=Get-Content -LiteralPath "$case/splice-monitor-stop.json" -Raw -Encoding UTF8|ConvertFrom-Json
     if($stop.reader -ne $record.reader -or $stop.sdl -ne $record.sdl -or $stop.framework -ne $record.framework){throw 'Wrong stream experiment modules on stop'}
     Move-Item -LiteralPath "$case/splice-monitor-stop.json" -Destination "$case/observed-stop.json"
    }
   }
  }
  $env:MLT_REPOSITORY="$s/production"
  Run 'monitor-stop' "$s/bin/mixed-timeline-check.exe" @($case,'splice-monitor-stop') -TimeoutSeconds 120 -KeepResult
  $regression=(New-Item -ItemType Directory -Path "$out/.deps/prototype" -Force).FullName
  foreach($asset in Get-ChildItem -LiteralPath "$s/regression" -File){Copy-Item -LiteralPath $asset.FullName -Destination $regression}
  if($cfg.files.PSObject.Properties['regression/s3.wav']){
   # Exercise the editor's latest-frame reader while the display consumes ordered frames.
   Run 'editor-lifecycle' "$s/bin/localcut.exe" @('--ui-test',$regression) -TimeoutSeconds 120
   $ui=Get-Content -LiteralPath "$regression/ui-result.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if(!$ui.passed -or !$ui.closeDuringExport -or !$ui.cancelledOutput -or (Test-Path -LiteralPath "$regression/$($ui.cancelledOutput)")){throw 'Editor playback edit or export cancellation failed'}
  }
  Run 'source-preview' "$s/bin/source-preview-tests.exe" @('-o',"$out/source-preview.txt,txt",'deliveredAudioAndCancellation','cancellationDisabledAudioAndClose') -TimeoutSeconds 300 -KeepResult
  Run 'source-pcm' "$s/bin/source-pcm-tests.exe" @('-o',"$out/source-pcm.txt,txt",'mp3ReturnsAudio','headSeek','trimmedProgram') -TimeoutSeconds 300 -KeepResult
  if(@($summary.steps|Where-Object {$_.exitCode -ne 0}).Count){throw "$suite checks failed; see $out"}
  $summary.status='passed'
  return
 }
 if($exportChecks){
  $env:MLT_REPOSITORY="$s/production"
  $case=(New-Item -ItemType Directory -Path "$out/fixture").FullName
  if($ReimportMp4){
   Copy-Item -LiteralPath "$s/inputs" -Destination "$case/inputs" -Recurse
   Run 'reimport-and-splice' "$s/bin/mixed-timeline-check.exe" @($case,'reimport-mp4') -TimeoutSeconds 900 -KeepResult
   if($summary.steps[-1].exitCode -eq 0){
    Run 'compare' $cfg.python @('-B',"$s/reimport.py",$case) -TimeoutSeconds 900 -KeepResult
   }
  }else{
   $phase=if($CompressedAudioBoundary){'compressed-audio-boundary'}elseif($InvalidRelocation){'invalid-relocation'}elseif($MixedAssetChange){'mixed-assets-change'}else{'export-change'}
   $preparePhase=if($InvalidRelocation){'prepare-invalid'}else{'prepare'}
   $comparePhase=if($InvalidRelocation){'compare-invalid'}else{'compare'}
   Run 'prepare' $cfg.python @('-B',"$s/export-change.py",$preparePhase,$case) -TimeoutSeconds 900
   if($PrepareOnly){$summary.status='passed';return}
   Run 'replace-relocate-retry' "$s/bin/mixed-timeline-check.exe" @($case,$phase) -TimeoutSeconds 900 -KeepResult
   if($summary.steps[-1].exitCode -eq 0){
    Run 'compare' $cfg.python @('-B',"$s/export-change.py",$comparePhase,$case) -TimeoutSeconds 900 -KeepResult
   }
  }
  $regression=(New-Item -ItemType Directory -Path "$out/.deps/prototype" -Force).FullName
  foreach($asset in Get-ChildItem -LiteralPath "$s/regression" -File){Copy-Item -LiteralPath $asset.FullName -Destination $regression}
  if($mixedAssets){
   $env:LOCALCUT_STILL_DIR="$out/stills"
   foreach($test in @('still-image-tests','still-editor-tests')){
    Run $test "$s/bin/$test.exe" @('-o',"$out/$test.txt,txt") -TimeoutSeconds 180 -KeepResult
   }
  }
  if($CompressedAudioBoundary -or $ReimportMp4){
   Run 'source-pcm' "$s/bin/source-pcm-tests.exe" @('-o',"$out/source-pcm.txt,txt",'mp3ReturnsAudio','headSeek','trimmedProgram:mp3') -TimeoutSeconds 300 -KeepResult
  }
  Run 'export-tests' "$s/bin/export-tests.exe" @('-o',"$out/export-tests.txt,txt") -TimeoutSeconds 360
  if(@($summary.steps|Where-Object {$_.exitCode -ne 0}).Count){throw "$suite checks failed; see $out"}
  $summary.status='passed'
  return
 }
 if($Bt601Color -and $cfg.files.PSObject.Properties['sdr-display.py']){
  $env:MLT_REPOSITORY="$s/production"
  $cases=@('tv-small','pc-small','tv-native','pc-native')
  $argsForDisplay=@('-B',"$s/sdr-display.py",'prepare',$out)
  if($cfg.files.PSObject.Properties['sample.json']){
   $binding=Get-Content "$s/sample.json" -Encoding UTF8 -Raw|ConvertFrom-Json
   $sample=Get-Item -LiteralPath $binding.path
   if($sample.Length -ne $binding.length -or $sample.LastWriteTimeUtc.Ticks.ToString() -ne $binding.mtime){throw 'Display sample changed'}
   $argsForDisplay+=$sample.FullName
   $cases+='recording'
  }
  Run 'display-inputs' $cfg.python $argsForDisplay
  foreach($variant in $cases){
   Run "display-$variant" "$s/bin/mixed-timeline-check.exe" @("$out/$variant",'sdr-display')
   $proof=Get-Content "$out/$variant/sdr-display.json" -Raw -Encoding UTF8|ConvertFrom-Json
   if($proof.status -ne 'passed' -or $proof.processContext.session -ne $session.Id -or
      (Resolve-Path $proof.reader).Path -ne (Resolve-Path "$s/production/mltavformat.dll").Path){throw "Invalid display run $variant"}
  }
  Run 'display-compare' $cfg.python (@('-B',"$s/sdr-display.py",'compare',$out)+$cases) -KeepResult
  foreach($exe in @('capture-tests','source-preview-tests')){
   Run $exe "$s/bin/$exe.exe" @('-o',"$out/$exe.txt,txt") -WorkingDirectory $TestRoot
  }
 }elseif($Bt601Color){
  $env:MLT_REPOSITORY="$s/production"
  $case=(New-Item -ItemType Directory -Path "$out/production").FullName
  Run 'color-range-model' "$s/bin/model-tests.exe" @('videoColorRangeRoundTrip','-o',"$out/color-range-model.txt,txt") -WorkingDirectory $TestRoot
  Run 'bt601-metadata' "$s/bin/timeline-tests.exe" @('unsupportedMetadata','-o',"$out/bt601-metadata.txt,txt") -WorkingDirectory $TestRoot
  Run 'bt601-prepare' $cfg.python @('-B',"$s/bt601.py",'prepare',$out)
  Run 'bt601-import' "$s/bin/mixed-timeline-check.exe" @("$out/fixture",'create')
  if($cfg.files.PSObject.Properties['legacy/mltavformat.dll']){
   try{
    $env:MLT_REPOSITORY="$s/legacy"
    Run 'missing-color-metadata' "$s/bin/mixed-timeline-check.exe" @("$out/fixture",'missing-color-metadata')
    $negative=Get-Content -Raw -Encoding UTF8 -LiteralPath "$out/fixture/missing-color-metadata.json"|ConvertFrom-Json
    if((Resolve-Path -LiteralPath $negative.reader).Path -ne (Resolve-Path -LiteralPath "$s/legacy/mltavformat.dll").Path){
     throw 'Wrong module loaded for missing metadata test'
    }
   }finally{$env:MLT_REPOSITORY="$s/production"}
  }
  $project="$out/fixture/mixed.json"
  Run 'bt601-pictures' "$s/bin/mixed-timeline-check.exe" @($case,'color',$project)
  Run 'bt601-encoder-input' "$s/bin/verify-export.exe" @($project,"$case/range.mp4",'15','112',"$out/encoder-input.json",'--strict-audio','--encoder-input-reference') -KeepResult
  Run 'bt601-relocation' "$s/bin/mixed-timeline-check.exe" @("$out/fixture",'stale-color')
  Run 'bt601-compare' $cfg.python @('-B',"$s/bt601.py",'compare',$out)
 }elseif($PreviewColor){
  $project="$s/fixture/mixed.json"
  foreach($version in @('baseline','production')){
   $env:MLT_REPOSITORY="$s/$version"
   $env:FRAMERAI_MIXED_PRODUCTION_MLT=$env:MLT_REPOSITORY
   $case=(New-Item -ItemType Directory -Path "$out/$version").FullName
   Run "$version-pictures" "$s/bin/mixed-timeline-check.exe" @($case,'color',$project)
  }
  Run 'direct-rgb' "$s/bin/verify-export.exe" @($project,"$out/production/range.mp4",'15','112',"$out/direct-rgb.json",'--strict-audio','--frames-dir',"$out/direct-frames") -KeepResult
  Run 'encoder-input' "$s/bin/verify-export.exe" @($project,"$out/production/range.mp4",'15','112',"$out/encoder-input.json",'--strict-audio','--encoder-input-reference') -KeepResult
  Run 'color-accuracy' $cfg.python @('-B',"$s/color.py",'accuracy',$out)
  foreach($source in @('pcm.mkv','aac.mp4')){
   foreach($round in 0..6){
    $order=if($round -eq 0 -or $round%2 -eq 1){@('baseline','production')}else{@('production','baseline')}
    foreach($version in $order){
     $env:MLT_REPOSITORY="$s/$version"
     $runName="$source-r$round-$version"
     Run $runName "$s/bin/decode-preview-benchmark.exe" @("$s/fixture/media/$source",$project,"$out/$runName.json",'--startup-only')
    }
   }
  }
  Run 'color-timing' $cfg.python @('-B',"$s/color.py",'timing',$out)
 }
 if(!$mixedTimeline){
  $env:MLT_REPOSITORY="$s/production"
  if($cfg.files.PSObject.Properties['bin/export-tests.exe']){
   foreach($exe in @('source-preview-tests','capture-tests','still-image-tests','still-editor-tests','export-tests')){
    Run $exe "$s/bin/$exe.exe" @('-o',"$out/$exe.txt,txt") -WorkingDirectory $TestRoot
   }
  }
  if(@($summary.steps|Where-Object {$_.exitCode -ne 0}).Count){throw "$suite checks failed; see the named reports"}
  $summary.status='passed'
  return
 }
 Run 'prepare' $cfg.python @('-B',"$s/check.py",'prepare',$out)
 $env:MLT_REPOSITORY="$s/observed"
 Run 'create' "$s/bin/mixed-timeline-check.exe" @($out,'create')
 foreach($phase in @('before','after')){
  if($phase -eq 'after'){
   Run 'move' $cfg.python @('-B',"$s/check.py",'move',$out)
   Run 'relocate' "$s/bin/mixed-timeline-check.exe" @($out,'relocate')
  }
  Run $phase "$s/bin/mixed-timeline-check.exe" @($out,$phase)
  $env:MLT_REPOSITORY="$s/production"
  Run "$phase-verify" "$s/bin/verify-export.exe" @("$out/mixed.json","$out/$phase.mp4",'15','112',"$out/$phase-export.json",'--strict-audio','--encoder-input-reference','--frames-dir',"$out/$phase-frames") -KeepResult
  $env:MLT_REPOSITORY="$s/observed"
 }
 Run 'compare' $cfg.python @('-B',"$s/check.py",'compare',$out) -KeepResult
 if($cfg.files.PSObject.Properties['bin/export-tests.exe']){
  $env:MLT_REPOSITORY="$s/production"
  Run 'export-regression' "$s/bin/export-tests.exe" @('-o',"$out/export-regression.txt,txt") -WorkingDirectory $TestRoot
 }
 if(@($summary.steps|Where-Object {$_.exitCode -ne 0}).Count){throw 'Mixed timeline checks failed; see the named step reports'}
 $summary.status='passed'
}catch{$summary.status='failed';$summary.error=$_.Exception.Message;throw}
finally{
 try {
  if((Get-Sha "$s/snapshot.json") -ne $manifest.hash){throw 'Mixed timeline snapshot changed during execution.'}
 }catch{$summary.status='failed';$summary.error=$_.Exception.Message;throw}
 finally{Save-Result;Write-Output "$suite evidence: $out"}
}
