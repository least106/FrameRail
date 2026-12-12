param([ValidateSet('Correctness','Short','Full','Regression','Fallback','SourcePerformance','SourceDiagnostic','SourceCorrectness','SourcePcm','SourceLongPcm','SourceHeadSeek','StartupLegacy','StartupDiagnostic','StartupBefore','StartupAfter','StartupDiagnosticAfter','StartupCorrectness','StartupFallback','StartupRegression')][string]$Mode='Correctness')
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskSession=Assert-IsolatedTestSession
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBin=Join-Path $ProjectRoot '.deps\build\session'
$taskBinding=Get-Content -LiteralPath "$ProjectRoot\.deps\decode-deployment.json" -Raw | ConvertFrom-Json
$taskConfig=Get-Content -LiteralPath "$ProjectRoot\.deps\decode-config.json" -Raw | ConvertFrom-Json
$taskDirectory=Join-Path $ProjectRoot ('.deps\decode-comparison\'+$env:FRAMERAI_TEST_JOB_ID)
if(Test-Path -LiteralPath $taskDirectory){throw 'Decode experiment directory already exists'}
New-Item -ItemType Directory -Path $taskDirectory | Out-Null
$taskProcesses=@();$taskTrials=@();$taskFailures=@();$taskFailure=$null
$taskOldDirectory=Get-Location;$taskSaved=@{}
foreach($taskKey in @('MLT_REPOSITORY','SDL_AUDIODRIVER','MLT_AVFORMAT_HWACCEL','MLT_AVFORMAT_HWACCEL_DEVICE','LOCALCUT_DECODE_DIAGNOSTIC','MLT_AVFORMAT_HWACCEL_PPS','LOCALCUT_STILL_DIR','LOCALCUT_PREVIEW_TIMING','LOCALCUT_CUDA_PRIMARY_CONTEXT','LOCALCUT_SOURCE_SINGLE_PRODUCER','LOCALCUT_MP3_ENCODER')){$taskSaved[$taskKey]=[Environment]::GetEnvironmentVariable($taskKey,'Process')}
function Save-DecodeJson([string]$Path,$Value){$Value | ConvertTo-Json -Depth 60 | Set-Content -LiteralPath $Path -Encoding UTF8}
function Assert-DecodeSnapshot {
 if(-not $taskBinding.files -or @($taskBinding.files).Count -eq 0){throw 'Empty experiment binding'}
 foreach($taskKey in @('source','motion','mixed','images','full')){if($taskConfig.$taskKey -ne $taskBinding.conditions.$taskKey){throw "Experiment project/source selection changed: $taskKey"}}
 foreach($taskBound in @($taskBinding.files)){
  if([string]$taskBound.sha256 -notmatch '^[a-fA-F0-9]{64}$' -or (Get-FileHash -LiteralPath $taskBound.path -Algorithm SHA256).Hash -ne $taskBound.sha256){throw "Changed experiment snapshot: $($taskBound.path)"}
 }
}
function Set-DecodeMode([string]$Decode){
 $env:LOCALCUT_DECODE_DIAGNOSTIC='1';$env:MLT_AVFORMAT_HWACCEL_PPS=$null
 if($Decode -eq 'software'){$env:MLT_AVFORMAT_HWACCEL=$null;$env:MLT_AVFORMAT_HWACCEL_DEVICE=$null}
 elseif($Decode -eq 'cuda'){$env:MLT_AVFORMAT_HWACCEL='cuda';$env:MLT_AVFORMAT_HWACCEL_DEVICE='0'}
 elseif($Decode -eq 'invalid-device'){$env:MLT_AVFORMAT_HWACCEL='cuda';$env:MLT_AVFORMAT_HWACCEL_DEVICE='99999'}
 else{throw "Unknown decode mode: $Decode"}
}
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class DecodeLoad {
 [DllImport("kernel32.dll")] static extern bool GetSystemTimes(out long idle,out long kernel,out long user);
 public static long[] Read(){long i,k,u;if(!GetSystemTimes(out i,out k,out u))throw new Exception("GetSystemTimes failed");return new long[]{i,k+u};}
}
"@
function Invoke-DecodeProcess([string]$Name,[string]$Exe,[string[]]$Arguments,[int]$Seconds){
 $null=Assert-IsolatedTestSession;Assert-DecodeSnapshot
 $taskLogs=Join-Path $taskDirectory $Name
 if(Test-Path -LiteralPath $taskLogs){throw "Process log already exists: $Name"}
 New-Item -ItemType Directory -Path $taskLogs | Out-Null
 $taskArgs=@($Arguments | ForEach-Object {if($_.Contains('"') -or $_.EndsWith('\')){throw 'Unsupported argument quoting'};'"'+$_+'"'})
 $taskProcess=$null;$taskCode=1;$taskError=$null;$taskWatch=[Diagnostics.Stopwatch]::StartNew();$taskSamples=@();$taskPrevious=[DecodeLoad]::Read()
 try{
  $taskStart=@{FilePath=$Exe;WorkingDirectory=$ProjectRoot;WindowStyle='Hidden';PassThru=$true;RedirectStandardOutput="$taskLogs\stdout.txt";RedirectStandardError="$taskLogs\stderr.txt"}
  if($Exe.StartsWith($taskBin+'\',[StringComparison]::OrdinalIgnoreCase) -or $Exe.StartsWith((Join-Path $ProjectRoot '.deps\build\source-preview-baseline\'),[StringComparison]::OrdinalIgnoreCase)){$taskStart.Remove('WindowStyle');$taskStart.NoNewWindow=$true}
  if($taskArgs.Count){$taskStart.ArgumentList=$taskArgs}
  $taskProcess=Start-Process @taskStart;[void]$taskProcess.Handle
  while(-not $taskProcess.WaitForExit(1000)){
   $taskCurrent=[DecodeLoad]::Read();$taskDelta=$taskCurrent[1]-$taskPrevious[1];$taskCpu=$null
   if($taskDelta -gt 0){$taskCpu=100*(1-($taskCurrent[0]-$taskPrevious[0])/[double]$taskDelta)}
   $taskPrevious=$taskCurrent;$taskAffinity=$null;$taskMemory=$null
   try{$taskProcess.Refresh();$taskAffinity=$taskProcess.ProcessorAffinity.ToInt64().ToString('x');$taskMemory=$taskProcess.WorkingSet64}catch{}
   $taskSamples += [pscustomobject]@{seconds=$taskWatch.Elapsed.TotalSeconds;systemCpuPercent=$taskCpu;runnerAffinityHex=$taskAffinity;runnerWorkingSetBytes=$taskMemory}
   if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskCode=124;throw "Process timeout: $Name"}
  }
  $taskCode=$taskProcess.ExitCode;if($null -eq $taskCode){throw 'Missing process exit code'}
 }catch{$taskError=$_.Exception.Message}
 finally{
  if($taskProcess){
   try{if(-not $taskProcess.HasExited){
    $taskKiller=Start-Process -FilePath "$env:SystemRoot\System32\taskkill.exe" -ArgumentList @('/PID',[string]$taskProcess.Id,'/T','/F') -WindowStyle Hidden -PassThru -RedirectStandardOutput "$taskLogs\cleanup.txt" -RedirectStandardError "$taskLogs\cleanup-error.txt"
    try{if(-not $taskKiller.WaitForExit(10000)){$taskKiller.Kill();throw 'Owned process cleanup timeout'}}finally{$taskKiller.Dispose()}
    if(-not $taskProcess.WaitForExit(10000)){throw 'Owned process did not stop'}
   }}catch{$taskCode=1;$taskError=$_.Exception.Message}finally{$taskProcess.Dispose()}
  }
  $taskWatch.Stop()
  $taskRecord=[pscustomobject]@{name=$Name;exe=$Exe;arguments=$Arguments;exitCode=$taskCode;error=$taskError;seconds=$taskWatch.Elapsed.TotalSeconds;session=$taskSession.Id;account=$taskSession.Account;decode=$env:MLT_AVFORMAT_HWACCEL;device=$env:MLT_AVFORMAT_HWACCEL_DEVICE;primaryContext=$env:LOCALCUT_CUDA_PRIMARY_CONTEXT;sourceSingleProducer=$env:LOCALCUT_SOURCE_SINGLE_PRODUCER;previewTiming=$env:LOCALCUT_PREVIEW_TIMING;decodeDiagnostic=$env:LOCALCUT_DECODE_DIAGNOSTIC;logs=$taskLogs;load=$taskSamples}
  $script:taskProcesses+=$taskRecord;Save-DecodeJson "$taskLogs\result.json" $taskRecord
 }
 Write-Host "$Name : exit $taskCode"
 if($taskError -or $taskCode -ne 0){throw "Failed $Name : $taskError (exit $taskCode); logs: $taskLogs"}
}
function Read-DecodeEvidence([string]$Name,[string]$Decode,[switch]$AllowFallback){
 $taskEvents=@()
 foreach($taskLine in [IO.File]::ReadLines("$taskDirectory\$Name\stderr.txt")){
  $taskIndex=$taskLine.IndexOf('LOCALCUT_DECODE ')
  if($taskIndex -ge 0){$taskEvents+=($taskLine.Substring($taskIndex+16) | ConvertFrom-Json)}
 }
 $taskFinalContexts=@{}
 foreach($taskEvent in $taskEvents){if($taskEvent.type -in @('summary','snapshot')){$taskFinalContexts[[string]$taskEvent.contextId]=$taskEvent}}
 $taskSummaries=@($taskFinalContexts.Values | Where-Object {($_.hardwareFrames+$_.softwareFrames) -gt 0})
 if($taskSummaries.Count -eq 0){throw "No actual decoder frame evidence: $Name"}
 $taskHardware=0;$taskSoftware=0
 foreach($taskItem in $taskSummaries){
  foreach($taskField in @('schema','type','decoder','request','requestedDevice','deviceInitStatus','deviceInitResult','deviceEvidenceCode','deviceName','deviceUuid','hardwareFrames','softwareFrames','frameFormat','downloadCount','downloadMs','downloadErrors','errors')){if(-not $taskItem.PSObject.Properties[$taskField]){throw "Missing decoder evidence field $taskField : $Name"}}
  if($taskItem.schema -ne 1 -or $taskItem.errors -ne 0){throw "Decode errors or unknown diagnostic schema: $Name"}
  $taskHardware+=$taskItem.hardwareFrames;$taskSoftware+=$taskItem.softwareFrames
  if($taskItem.hardwareFrames -gt 0){
   $taskExpectedFlags=if($env:LOCALCUT_CUDA_PRIMARY_CONTEXT -eq '1'){1}else{0}
   if(($taskExpectedFlags -ne 0 -and -not $taskItem.PSObject.Properties['contextFlags']) -or ($taskItem.PSObject.Properties['contextFlags'] -and $taskItem.contextFlags -ne $taskExpectedFlags)){throw "CUDA context policy was not applied: $Name"}
  }
  if($taskItem.hardwareFrames -gt 0 -and ($taskItem.deviceEvidenceCode -ne 0 -or $taskItem.deviceInitStatus -ne 'ok' -or $taskItem.deviceInitResult -lt 0 -or $taskItem.frameFormat -ne 'cuda' -or $taskItem.downloadCount -ne $taskItem.hardwareFrames -or $taskItem.request -ne 'cuda' -or $taskItem.requestedDevice -ne '0')){throw "Incomplete actual CUDA hardware evidence: $Name"}
  if($Decode -eq 'cuda' -and $taskItem.softwareFrames -gt 0 -and (-not $AllowFallback -or $taskItem.decoder -ne 'ffv1' -or $taskItem.deviceInitStatus -ne 'unsupported-codec' -or $taskItem.hardwareFrames -ne 0)){throw "Unexpected software fallback: $Name"}
  if($Decode -eq 'software' -and ($taskItem.request -ne 'software' -or $taskItem.deviceInitStatus -ne 'not-requested' -or $taskItem.downloadCount -ne 0)){throw "Software request/evidence mismatch: $Name"}
  if($Decode -eq 'invalid-device' -and ($taskItem.request -ne 'cuda' -or $taskItem.requestedDevice -ne '99999' -or $taskItem.deviceInitStatus -ne 'failed' -or $taskItem.deviceInitResult -ge 0)){throw "No actual invalid-device initialization failure: $Name"}
  if($taskItem.downloadErrors -gt 0){throw "Hardware frame download failed: $Name"}
  if($taskItem.hardwareFrames -gt 0 -and ($taskItem.deviceName -notmatch 'RTX 5070 Ti' -or -not $taskItem.deviceUuid)){throw "Actual CUDA context identity missing/wrong: $Name"}
 }
 if($Decode -eq 'software' -and $taskHardware -ne 0){throw "Software baseline used hardware frames: $Name"}
 if($Decode -eq 'cuda' -and -not $AllowFallback -and ($taskHardware -le 0 -or $taskSoftware -ne 0)){throw "Hardware sample fell back to software: $Name"}
 if($Decode -eq 'invalid-device' -and ($taskHardware -ne 0 -or $taskSoftware -le 0)){throw "Initialization failure was not a visible software fallback: $Name"}
 $taskEvidence=[pscustomobject]@{name=$Name;mode=$Decode;hardwareFrames=$taskHardware;softwareFrames=$taskSoftware;fallback=($Decode -ne 'software' -and $taskSoftware -gt 0);summaries=$taskSummaries;events=$taskEvents}
 Save-DecodeJson "$taskDirectory\$Name\decoder-evidence.json" $taskEvidence
 return $taskEvidence
}
function Invoke-DecodeExport([string]$Name,[string]$Project,[string]$Decode,[switch]$Verify,[switch]$AllowFallback,[int]$Deadline=300){
 Set-DecodeMode $Decode
 $taskOutput="$taskDirectory\$Name.mp4";$taskResult="$taskDirectory\$Name-export.json"
 Invoke-DecodeProcess $Name "$taskBin\export-benchmark.exe" @('run',$Project,$taskOutput,$taskResult,"$Deadline",'--codec','h264_nvenc','--quality','current','--container','mp4') ($Deadline+30)
 $taskRun=Get-Content -LiteralPath $taskResult -Raw | ConvertFrom-Json
 $taskDiag=Get-Content -LiteralPath $taskRun.diagnostic -Raw | ConvertFrom-Json
 if($taskRun.error -or $taskRun.harnessTimeout -or $taskDiag.status -ne 'success' -or $taskDiag.totalMs -ne $taskDiag.phaseSumMs){throw "Export failed: $Name"}
 if($taskDiag.settings.vcodec -ne 'h264_nvenc' -or $taskDiag.settings.preset -ne 'p5' -or $taskDiag.settings.quality -ne 20 -or $taskDiag.settings.audioBitrate -ne 320000 -or $taskDiag.settings.container -ne 'mp4'){throw "Export settings changed: $Name"}
 foreach($taskPhase in @('frame_count','decode_check','commit')){if(@($taskDiag.phases | Where-Object {$_.name -eq $taskPhase -and $_.result -eq 'complete'}).Count -ne 1){throw "Missing completed $taskPhase"}}
 $taskEvidence=Read-DecodeEvidence $Name $Decode -AllowFallback:$AllowFallback
 $taskVerification=$null
 if($Verify){
  # Independent reference must always use software, including for CUDA exports.
  Set-DecodeMode 'software'
  $taskBegin=[string]$taskDiag.range[0];$taskEnd=[string]$taskDiag.range[1]
  $taskOptions=@($Project,$taskOutput,$taskBegin,$taskEnd,"$taskDirectory\$Name-comparison.json",'--strict-audio','--frames-dir',"$taskDirectory\$Name-frames",'--audio-evidence-dir',"$taskDirectory\$Name-pcm")
  if([int]$taskEnd -gt 1800){$taskOptions+=@('--sparse-pictures','--sample-audio')}
  Invoke-DecodeProcess ($Name+'-compare') "$taskBin\verify-export.exe" $taskOptions 300
  $taskVerification=Get-Content -LiteralPath "$taskDirectory\$Name-comparison.json" -Raw | ConvertFrom-Json
  if(-not $taskVerification.pictureTolerancePassed -or -not $taskVerification.audioComparisonPassed -or $taskVerification.audioComparisonShiftSamples -ne 0){throw "Independent export correctness failed: $Name"}
 }
 $taskTrial=[pscustomobject]@{kind='export';name=$Name;decode=$Decode;project=$Project;diagnostic=$taskRun.diagnostic;totalMs=$taskDiag.totalMs;phases=$taskDiag.phases;evidence=$taskEvidence;comparison=$taskVerification}
 $script:taskTrials+=$taskTrial
}
try{
 $env:LOCALCUT_CUDA_PRIMARY_CONTEXT=if($Mode -in @('StartupAfter','StartupDiagnosticAfter','StartupCorrectness','StartupFallback','StartupRegression')){'1'}else{$null}
 $env:LOCALCUT_PREVIEW_TIMING=$null
 $env:LOCALCUT_SOURCE_SINGLE_PRODUCER=$null
 Set-Location -LiteralPath $ProjectRoot;$env:SDL_AUDIODRIVER='dummy';$env:LOCALCUT_STILL_DIR=Join-Path $taskDirectory 'fixtures'
 Assert-DecodeSnapshot
 # A test deployment can share its base MLT installation with the editor through
 # a junction. Load a candidate from the separately fingerprinted module directory.
 if($taskBinding.conditions.mltRepository){
  $taskRepository=(Resolve-Path -LiteralPath $taskBinding.conditions.mltRepository).Path
  $taskBoundPaths=@($taskBinding.files | ForEach-Object {$_.path})
  $taskAvformat=Join-Path $taskRepository 'mltavformat.dll'
  if($taskAvformat -notin $taskBoundPaths){throw 'Candidate avformat module is missing from deployment binding'}
  foreach($taskModule in Get-ChildItem -LiteralPath $taskRepository -File -Filter '*.dll'){
   if($taskModule.FullName -notin $taskBoundPaths){throw "Unbound MLT module: $($taskModule.FullName)"}
  }
  $env:MLT_REPOSITORY=$taskRepository
 }
 Copy-Item -LiteralPath "$ProjectRoot\.deps\decode-deployment.json" -Destination "$taskDirectory\deployment.json"
 Copy-Item -LiteralPath "$ProjectRoot\.deps\decode-config.json" -Destination "$taskDirectory\config.json"
 if($Mode -eq 'SourceLongPcm'){
  Save-DecodeJson "$taskDirectory\plan.json" ([pscustomobject]@{
   mode=$Mode;job=$env:FRAMERAI_TEST_JOB_ID;account=$taskSession.Account;session=$taskSession.Id
   durationSeconds=960;nativeRate=44100;outputRate=48000;timeBase='1/1000';channels=2;packetSamples=@(997,1531)
   inputs=@('PCM audio only','same PCM packets with copied real video','same video with a gap in PCM packets');decoder='software';sdl='dummy'
   order=@('warmup','round1','round2','round3','separate packet trace','sparse cancellation trace');cache='system cache retained; fresh process per pass'
   endpoints=@('reader PCM','matching SDL frame','Qt ruler release and resume, audio on then video-only control')
   directMaxError=.0001;sdlMaxError=.001;identifiableLagSamples=0;reference='independent sequential FFmpeg decode'
  })
 }else{
  Save-DecodeJson "$taskDirectory\plan.json" ([pscustomobject]@{mode=$Mode;primaryContext=$env:LOCALCUT_CUDA_PRIMARY_CONTEXT;job=$env:FRAMERAI_TEST_JOB_ID;account=$taskSession.Account;sid=$taskSession.UserSid;session=$taskSession.Id;rgbRmseLimit=1;exportRgbLimit=8;audioNormalizedLimit=.12;silenceAbsoluteLimit=.00001;identifiableLag=0;preview='960x540, distinct request version/serial at paint completion';encoding='h264_nvenc p5 CQ20 MP4 AAC320k';improvementThreshold=.10;baselineVariation='range of three software rounds';cache='OS cache not flushed; first process and warmup separate; never called cold';timing='program presentation excludes RDP transport and physical scanout';affinity='unchanged, auxiliary load recorded';order=@('warmup:software,cuda','round1:software,cuda','round2:cuda,software','round3:software,cuda')})
 }
 if($Mode -like 'Source*' -and $Mode -ne 'SourceLongPcm'){
  Save-DecodeJson "$taskDirectory\source-plan.json" ([pscustomobject]@{mode=$Mode;baselineCommit='706bba3150a1a6068850ebf252f96953645e3b01';baselineDirectory='.deps/build/source-preview-baseline';candidate='LOCALCUT_SOURCE_SINGLE_PRODUCER=1';softwareOnlyTiming=$true;defaultAdoption=$true;absolutePcmGate='Decided from current strict PCM reports; never inferred from performance or comparative equality';order=@('warmup:baseline,candidate','round1:baseline,candidate','round2:candidate,baseline','round3:baseline,candidate');sourceImportFraction=.10;absoluteImprovement='exceeds baseline three-round range';regression='all three candidate values worse and median delta exceeds baseline range';diagnosticTiming='separate job; disabled in SourcePerformance'})
 }
 Set-DecodeMode 'software'
 Invoke-DecodeProcess 'ffmpeg-version' (Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffmpeg.exe') @('-version') 15
 $taskNvidia=(Get-Command nvidia-smi.exe -ErrorAction Stop).Source
 Invoke-DecodeProcess 'gpu-inventory' $taskNvidia @('--query-gpu=index,name,uuid,driver_version,memory.total','--format=csv') 15
 if($Mode -in @('Correctness','StartupCorrectness')){
  foreach($taskScene in @('motion','mixed','images')){foreach($taskDecode in @('software','cuda')){Invoke-DecodeExport "$taskScene-$taskDecode-export" $taskConfig.$taskScene $taskDecode -Verify -AllowFallback:($taskScene -eq 'images')}}
  foreach($taskScene in @('motion','mixed','images')){
   $taskProject=$taskConfig.$taskScene
   foreach($taskDecode in @('software','cuda')){
    Set-DecodeMode $taskDecode;$taskName="$taskScene-$taskDecode"
    Invoke-DecodeProcess $taskName "$taskBin\decode-correctness.exe" @('capture',$taskProject,"$taskDirectory\$taskName-frames",$taskDecode) 300
    $null=Read-DecodeEvidence $taskName $taskDecode -AllowFallback:($taskScene -eq 'images')
   }
   Set-DecodeMode 'software'
   Invoke-DecodeProcess "$taskScene-compare" "$taskBin\decode-correctness.exe" @('compare',"$taskDirectory\$taskScene-software-frames","$taskDirectory\$taskScene-cuda-frames","$taskDirectory\$taskScene-rgb-pcm.json") 120
  }
  foreach($taskDecode in @('software','cuda')){
   Set-DecodeMode $taskDecode;$taskName="source-$taskDecode"
   Invoke-DecodeProcess $taskName "$taskBin\decode-correctness.exe" @('capture',$taskConfig.motion,"$taskDirectory\$taskName-frames",$taskDecode,'--source') 300
   $null=Read-DecodeEvidence $taskName $taskDecode
  }
  Set-DecodeMode 'software'
  Invoke-DecodeProcess 'source-compare' "$taskBin\decode-correctness.exe" @('compare',"$taskDirectory\source-software-frames","$taskDirectory\source-cuda-frames","$taskDirectory\source-rgb.json") 120
  Set-DecodeMode 'invalid-device'
  Invoke-DecodeProcess 'invalid-device' "$taskBin\decode-correctness.exe" @('capture',$taskConfig.motion,"$taskDirectory\invalid-device-frames",'cuda') 300
  $null=Read-DecodeEvidence 'invalid-device' 'invalid-device'
  Set-DecodeMode 'software'
  Invoke-DecodeProcess 'invalid-device-compare' "$taskBin\decode-correctness.exe" @('compare',"$taskDirectory\motion-software-frames","$taskDirectory\invalid-device-frames","$taskDirectory\invalid-device-rgb-pcm.json") 120
  foreach($taskAction in @('cancel','destroy')){
   Set-DecodeMode 'cuda';$taskName="export-$taskAction"
   Invoke-DecodeProcess $taskName "$taskBin\decode-correctness.exe" @('lifecycle-export',$taskConfig.motion,"$taskDirectory\$taskName-artifacts",$taskAction) 60
   $taskFirstHardware=@()
   foreach($taskLine in [IO.File]::ReadLines("$taskDirectory\$taskName\stderr.txt")){
    $taskIndex=$taskLine.IndexOf('LOCALCUT_DECODE ');if($taskIndex -lt 0){continue}
    $taskFrame=$taskLine.Substring($taskIndex+16) | ConvertFrom-Json
    if($taskFrame.type -eq 'hardwareFrame' -and $taskFrame.hardwareFrames -gt 0 -and $taskFrame.frameFormat -eq 'cuda' -and $taskFrame.request -eq 'cuda' -and $taskFrame.requestedDevice -eq '0' -and $taskFrame.deviceInitStatus -eq 'ok' -and $taskFrame.deviceEvidenceCode -eq 0 -and $taskFrame.deviceName -match 'RTX 5070 Ti' -and $taskFrame.deviceUuid){$taskFirstHardware+=$taskFrame}
   }
   Save-DecodeJson "$taskDirectory\$taskName\first-hardware-frame.json" @($taskFirstHardware)
   if($taskFirstHardware.Count -eq 0){throw "No real CUDA frame before export $taskAction"}
  }
 }elseif($Mode -eq 'Short'){
  $taskGate=Get-Content -LiteralPath $taskConfig.correctnessSummary -Raw | ConvertFrom-Json
  if(-not $taskGate.success -or $taskGate.mode -ne 'Correctness'){throw 'Correctness gate has not passed'}
  $taskGateBinding=Get-Content -LiteralPath (Join-Path (Split-Path $taskConfig.correctnessSummary) 'deployment.json') -Raw | ConvertFrom-Json
  if(($taskGateBinding.files | ConvertTo-Json -Depth 10 -Compress) -ne ($taskBinding.files | ConvertTo-Json -Depth 10 -Compress)){throw 'Correctness used a different snapshot'}
  foreach($taskRound in 0..3){
   $taskOrder=@('software','cuda');if($taskRound -eq 2){$taskOrder=@('cuda','software')}
   foreach($taskScene in @('motion','mixed')){foreach($taskDecode in $taskOrder){
    Set-DecodeMode $taskDecode;$taskName="preview-$taskScene-r$taskRound-$taskDecode"
    Invoke-DecodeProcess $taskName "$taskBin\decode-preview-benchmark.exe" @($taskConfig.source,$taskConfig.$taskScene,"$taskDirectory\$taskName.json") 240
    $taskEvidence=Read-DecodeEvidence $taskName $taskDecode
    $taskReport=Get-Content -LiteralPath "$taskDirectory\$taskName.json" -Raw | ConvertFrom-Json
    $taskTrials+=[pscustomobject]@{kind='preview';name=$taskName;round=$taskRound;scene=$taskScene;decode=$taskDecode;report=$taskReport;evidence=$taskEvidence}
    Invoke-DecodeExport "export-$taskScene-r$taskRound-$taskDecode" $taskConfig.$taskScene $taskDecode
   }
    Set-DecodeMode 'software'
    $taskCompareName="preview-$taskScene-r$taskRound-compare"
    Invoke-DecodeProcess $taskCompareName "$taskBin\decode-correctness.exe" @('compare-preview',"$taskDirectory\preview-$taskScene-r$taskRound-software.json","$taskDirectory\preview-$taskScene-r$taskRound-cuda.json","$taskDirectory\$taskCompareName.json") 120
   }
  }
 }elseif($Mode -in @('StartupDiagnostic','StartupDiagnosticAfter')){
  # Fixed before measurement: one warmup and three alternating on/off pairs
  # for each decoder. Both diagnostics change together; no media/system policy changes.
  foreach($taskRound in 0..3){
   $taskSettings=@('on','off');if($taskRound -eq 2){$taskSettings=@('off','on')}
   foreach($taskDecode in @('software','cuda')){foreach($taskSetting in $taskSettings){
    Set-DecodeMode $taskDecode
    $env:LOCALCUT_PREVIEW_TIMING=if($taskSetting -eq 'on'){'1'}else{$null}
    if($taskSetting -eq 'off'){$env:LOCALCUT_DECODE_DIAGNOSTIC=$null}
    $taskName="startup-r$taskRound-$taskDecode-$taskSetting"
    Invoke-DecodeProcess $taskName "$taskBin\decode-preview-benchmark.exe" @($taskConfig.source,$taskConfig.motion,"$taskDirectory\$taskName.json",'--startup-only') 120
    $taskEvidence=$null;if($taskSetting -eq 'on'){$taskEvidence=Read-DecodeEvidence $taskName $taskDecode}
    $taskReport=Get-Content -LiteralPath "$taskDirectory\$taskName.json" -Raw | ConvertFrom-Json
    $taskTrials+=[pscustomobject]@{kind='startup-diagnostic';round=$taskRound;decode=$taskDecode;diagnostic=$taskSetting;report=$taskReport;evidence=$taskEvidence}
   }}
  }
 }elseif($Mode -in @('StartupBefore','StartupAfter')){
  # Performance samples omit both diagnostic streams. Actual decoder identity
  # and timings are verified separately by StartupDiagnostic on this same snapshot.
  foreach($taskRound in 0..3){
   $taskOrder=@('software','cuda');if($taskRound -eq 2){$taskOrder=@('cuda','software')}
   foreach($taskScene in @('motion','mixed')){foreach($taskDecode in $taskOrder){
    Set-DecodeMode $taskDecode;$env:LOCALCUT_DECODE_DIAGNOSTIC=$null;$env:LOCALCUT_PREVIEW_TIMING=$null
    $taskName="preview-$taskScene-r$taskRound-$taskDecode"
    Invoke-DecodeProcess $taskName "$taskBin\decode-preview-benchmark.exe" @($taskConfig.source,$taskConfig.$taskScene,"$taskDirectory\$taskName.json") 240
    $taskReport=Get-Content -LiteralPath "$taskDirectory\$taskName.json" -Raw | ConvertFrom-Json
    $taskTrials+=[pscustomobject]@{kind='preview';name=$taskName;round=$taskRound;scene=$taskScene;decode=$taskDecode;report=$taskReport;actualDecoderEvidence='separate StartupDiagnostic job; diagnostics disabled here'}
   }
    Set-DecodeMode 'software';$env:LOCALCUT_DECODE_DIAGNOSTIC=$null
    $taskCompareName="preview-$taskScene-r$taskRound-compare"
    Invoke-DecodeProcess $taskCompareName "$taskBin\decode-correctness.exe" @('compare-preview',"$taskDirectory\preview-$taskScene-r$taskRound-software.json","$taskDirectory\preview-$taskScene-r$taskRound-cuda.json","$taskDirectory\$taskCompareName.json") 120
   }
  }
 }elseif($Mode -in @('SourcePerformance','SourceDiagnostic')){
  $taskBaseline=Join-Path $ProjectRoot '.deps\build\source-preview-baseline'
  foreach($taskRound in 0..3){
   $taskOrder=@('baseline','candidate');if($taskRound -eq 2){$taskOrder=@('candidate','baseline')}
   $taskScenes=if($Mode -eq 'SourceDiagnostic'){@('motion')}else{@('motion','mixed')}
   foreach($taskScene in $taskScenes){foreach($taskVariant in $taskOrder){
    Set-DecodeMode 'software'
    $env:LOCALCUT_PREVIEW_TIMING=if($Mode -eq 'SourceDiagnostic'){'1'}else{$null}
    if($Mode -eq 'SourcePerformance'){$env:LOCALCUT_DECODE_DIAGNOSTIC=$null}
    $env:LOCALCUT_SOURCE_SINGLE_PRODUCER=if($taskVariant -eq 'candidate'){'1'}else{$null}
    $taskName="source-$taskScene-r$taskRound-$taskVariant"
    $taskExecutable=if($taskVariant -eq 'baseline'){"$taskBaseline\decode-preview-benchmark.exe"}else{"$taskBin\decode-preview-benchmark.exe"}
    $taskArguments=@($taskConfig.source,$taskConfig.$taskScene,"$taskDirectory\$taskName.json")
    if($Mode -eq 'SourceDiagnostic'){$taskArguments+='--startup-only'}
    Invoke-DecodeProcess $taskName $taskExecutable $taskArguments 240
    $taskEvidence=$null;if($Mode -eq 'SourceDiagnostic'){$taskEvidence=Read-DecodeEvidence $taskName 'software'}
    $taskTrials+=[pscustomobject]@{kind='source-preview';variant=$taskVariant;round=$taskRound;scene=$taskScene;report="$taskDirectory\$taskName.json";evidence=$taskEvidence}
   }
    if($Mode -eq 'SourcePerformance'){Invoke-DecodeProcess "source-$taskScene-r$taskRound-compare" "$taskBin\decode-correctness.exe" @('compare-source-preview',"$taskDirectory\source-$taskScene-r$taskRound-baseline.json","$taskDirectory\source-$taskScene-r$taskRound-candidate.json","$taskDirectory\source-$taskScene-r$taskRound-compare.json") 120}
   }
  }
 }elseif($Mode -eq 'SourceLongPcm'){
  Set-DecodeMode 'software'
  $env:LOCALCUT_DECODE_DIAGNOSTIC=$null
  $taskFixtures=Join-Path $taskDirectory 'long-pcm'
  $taskShell=Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
  Invoke-DecodeProcess 'prepare-long-pcm' $taskShell @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\New-LongPcmFixture.ps1",'-Video',$taskConfig.source,'-Directory',$taskFixtures) 300
  foreach($taskPass in @('warmup','round1','round2','round3','index-trace')){
   $taskKind=if($taskPass -eq 'index-trace'){'trace'}else{'timing'}
   $taskReport=Join-Path $taskDirectory ("long-pcm-$taskPass.json")
   Invoke-DecodeProcess ("long-pcm-$taskPass") "$taskBin\long-pcm-benchmark.exe" @($taskFixtures,$taskReport,$taskKind) 300
   if((Get-Content -LiteralPath $taskReport -Raw -Encoding UTF8|ConvertFrom-Json).status -ne 'success'){throw "Incomplete long PCM report: $taskPass"}
  }
  $taskSparse=Join-Path $taskFixtures 'sparse.mkv'
  $taskGapReport=Join-Path $taskDirectory 'long-pcm-gap-trace.json'
  Invoke-DecodeProcess 'prepare-pcm-gap' (Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffmpeg.exe') @('-nostdin','-hide_banner','-v','error','-n','-i',(Join-Path $taskFixtures 'video-pcm.mkv'),'-map','0:v:0','-map','0:a:0','-c','copy','-bsf:a',"noise=amount=0:drop='between(pts,3008,954999)'",$taskSparse) 300
  Invoke-DecodeProcess 'long-pcm-gap-trace' "$taskBin\long-pcm-benchmark.exe" @($taskFixtures,$taskGapReport,'gap-trace',$taskSparse) 300
  $taskTimedReports=@(1..3|ForEach-Object {Join-Path $taskDirectory "long-pcm-round$_.json"})
  & "$PSScriptRoot\Measure-LongPcmResults.ps1" -TimingReports $taskTimedReports -TraceReport (Join-Path $taskDirectory 'long-pcm-index-trace.json') -GapTraceReport $taskGapReport -OutputPath (Join-Path $taskDirectory 'long-pcm-summary.json')
 }elseif($Mode -in @('SourcePcm','SourceHeadSeek')){
  Save-DecodeJson "$taskDirectory\pcm-plan.json" ([pscustomobject]@{reference='Independent FFmpeg sequential decode';signal='Nonperiodic stereo chirps and asymmetric transients; WAV 48k/44.1k, tagged CBR MP3 48k, VBR MP3 44.1k, MPEG-2 MP3 24k, untagged MP3 48k, dual-stream MKV, AAC MP4 and real source';graphs=@('original','single-producer');directPcmLimit=.0001;sdlPcmLimit=.001;identifiableLagSamples=0;alignment='In place; best lag is diagnostic only, never used to shift';mp3Audibility='Non-silent fixture peak >0.01; does not establish alignment';focusedSelection='MP3 audibility, strict MP3 and AAC direct/SDL seeks, and a trimmed MP3 program export';native44='Separately measured to distinguish timestamp precision from resampling';defaultSourceGraph='single-producer';mltRepository=$env:MLT_REPOSITORY})
  Set-DecodeMode 'software'
  $env:LOCALCUT_DECODE_DIAGNOSTIC=$null
  if($taskConfig.mp3Encoder -ne $taskBinding.conditions.mp3Encoder){throw 'MP3 fixture encoder differs from frozen binding'}
  $env:LOCALCUT_MP3_ENCODER=[string]$taskConfig.mp3Encoder
  if(-not $env:LOCALCUT_MP3_ENCODER -or -not (Test-Path -LiteralPath $env:LOCALCUT_MP3_ENCODER)){throw 'Configure mp3Encoder for the test-only libmp3lame fixture encoder'}
  $taskPcmArgs=@('-o',"$taskDirectory\source-pcm.txt,txt")
  if($Mode -eq 'SourceHeadSeek'){$taskPcmArgs+=@('mp3ReturnsAudio','headSeek','trimmedProgram:mp3')}
  Invoke-DecodeProcess 'source-pcm' "$taskBin\source-pcm-tests.exe" $taskPcmArgs 300
 }elseif($Mode -eq 'SourceCorrectness'){
  $env:LOCALCUT_SOURCE_SINGLE_PRODUCER='1'
  foreach($taskDecode in @('software','cuda','invalid-device')){
   Set-DecodeMode $taskDecode
   try {
    Invoke-DecodeProcess "source-tests-$taskDecode" "$taskBin\source-preview-tests.exe" @('-o',"$taskDirectory\source-tests-$taskDecode.txt,txt") 300
    if([IO.File]::ReadAllText("$taskDirectory\source-tests-$taskDecode.txt") -notmatch 'Totals:\s+\d+ passed, 0 failed, 0 skipped'){throw "Source suite failed: $taskDecode"}
   }catch{$taskFailures+=$_.Exception.Message}
  }
  # Test the shipping editor default and its rollback on the same two-stream input.
  Set-DecodeMode 'software'
  $env:LOCALCUT_DECODE_DIAGNOSTIC=$null
  $env:LOCALCUT_PREVIEW_TIMING='1'
  foreach($taskSetting in @('default','rollback')){
   $taskName="source-graph-$taskSetting"
   $taskSingle=$taskSetting -eq 'default'
   $env:LOCALCUT_SOURCE_SINGLE_PRODUCER=if($taskSingle){$null}else{'0'}
   $taskExpected=if($taskSingle){1}else{2}
   try {
    $taskPath=Join-Path $taskDirectory ($taskName+'.json')
    Invoke-DecodeProcess $taskName "$taskBin\decode-preview-benchmark.exe" @($taskConfig.source,$taskConfig.motion,$taskPath,'--startup-only') 120
    $taskReport=Get-Content -LiteralPath $taskPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if($taskReport.status -ne 'success' -or $taskReport.sourceSingleProducerEnabled -ne $taskSingle -or @($taskReport.knownSourceOpens).Count -ne 3){throw "Source graph selection failed: $taskSetting"}
    foreach($taskOpen in (@($taskReport.sourceFirstOpen)+@($taskReport.knownSourceOpens))){
     $taskConstructed=$taskOpen.pipeline.producerConstruction
     if(-not $taskConstructed -or @($taskConstructed).Count -ne $taskExpected){throw "Expected $taskExpected source producers: $taskName"}
    }
   }catch{$taskFailures+=$_.Exception.Message}
  }
 }elseif($Mode -eq 'StartupLegacy'){
  foreach($taskDecode in @('software','cuda')){
   Set-DecodeMode $taskDecode
   $taskName="legacy-motion-$taskDecode"
   Invoke-DecodeProcess $taskName "$taskBin\decode-preview-benchmark.exe" @($taskConfig.source,$taskConfig.motion,"$taskDirectory\$taskName.json") 240
   $taskEvidence=Read-DecodeEvidence $taskName $taskDecode
   $taskTrials+=[pscustomobject]@{kind='legacy-preview';name=$taskName;decode=$taskDecode;evidence=$taskEvidence}
  }
  Set-DecodeMode 'software'
  Invoke-DecodeProcess 'legacy-pixels' "$taskBin\decode-correctness.exe" @('compare-preview',"$taskDirectory\legacy-motion-software.json","$taskDirectory\legacy-motion-cuda.json","$taskDirectory\legacy-pixels.json") 120
 }elseif($Mode -in @('Fallback','StartupFallback')){
  Set-DecodeMode 'software'
  $taskFallbackSource=Join-Path $taskDirectory 'unsupported-ffv1.mkv'
  $taskFallbackFixture=Join-Path $taskDirectory 'ffv1-projects'
  $taskFfmpeg=Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffmpeg.exe'
  $taskFfprobe=Join-Path $env:LOCALCUT_FFMPEG_BIN 'ffprobe.exe'
  # Exactly 900 frames are necessary because the existing prepare command rejects
  # sources shorter than 30 seconds. Small geometry keeps this supplemental test
  # short; no playback, export timing, or performance claim is involved.
  Invoke-DecodeProcess 'ffv1-generate' $taskFfmpeg @('-hide_banner','-v','error','-n','-f','lavfi','-i','testsrc2=size=320x180:rate=30','-frames:v','900','-an','-c:v','ffv1','-level','3','-pix_fmt','yuv420p','-color_primaries','bt709','-color_trc','bt709','-colorspace','bt709','-color_range','tv','-threads','2','-f','matroska',$taskFallbackSource) 60
  Invoke-DecodeProcess 'ffv1-probe' $taskFfprobe @('-v','error','-select_streams','v:0','-count_frames','-show_entries','stream=codec_name,width,height,pix_fmt,r_frame_rate,nb_read_frames','-of','json',$taskFallbackSource) 30
  $taskFallbackProbe=Get-Content -LiteralPath "$taskDirectory\ffv1-probe\stdout.txt" -Raw | ConvertFrom-Json
  $taskFallbackStreams=@($taskFallbackProbe.streams)
  if($taskFallbackStreams.Count -ne 1){throw 'FFV1 fixture has unexpected stream selection'}
  $taskFallbackStream=$taskFallbackStreams[0]
  if($taskFallbackStream.codec_name -ne 'ffv1' -or $taskFallbackStream.width -ne 320 -or $taskFallbackStream.height -ne 180 -or $taskFallbackStream.pix_fmt -ne 'yuv420p' -or $taskFallbackStream.r_frame_rate -ne '30/1' -or [int]$taskFallbackStream.nb_read_frames -ne 900){throw 'Generated fallback fixture is not the fixed 900-frame FFV1 input'}
  Invoke-DecodeProcess 'ffv1-prepare' "$taskBin\export-benchmark.exe" @('prepare',$taskFallbackSource,$taskFallbackFixture) 30
  $taskFallbackProject=Join-Path $taskFallbackFixture 'short-direct.json'
  $taskFallbackModel=Get-Content -LiteralPath $taskFallbackProject -Raw | ConvertFrom-Json
  if($taskFallbackModel.version -ne 6){throw 'Fallback fixture must use the production v6 writer'}
  # Generated inputs are frozen independently in this job. They are not added to
  # the real-source performance conditions or used as timing samples.
  $taskFallbackBinding=@($taskFallbackSource,$taskFallbackProject,(Join-Path $taskFallbackFixture 'manifest.json')) | ForEach-Object {
   [pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash;bytes=(Get-Item -LiteralPath $_).Length}
  }
  Save-DecodeJson "$taskDirectory\fallback-fixture-binding.json" @($taskFallbackBinding)
  foreach($taskDecode in @('software','cuda')){
   foreach($taskBound in $taskFallbackBinding){if((Get-FileHash -LiteralPath $taskBound.path -Algorithm SHA256).Hash -ne $taskBound.sha256){throw "Fallback fixture changed: $($taskBound.path)"}}
   Set-DecodeMode $taskDecode
   $taskName="ffv1-$taskDecode"
   # Native-size capture exercises 24 fixed non-monotonic requests, source
   # endpoints, graph teardown and two reopens, without creating 1080p images.
   Invoke-DecodeProcess $taskName "$taskBin\decode-correctness.exe" @('capture',$taskFallbackProject,"$taskDirectory\$taskName-frames",$taskDecode,'--source') 120
   $taskEvidence=Read-DecodeEvidence $taskName $taskDecode -AllowFallback:($taskDecode -eq 'cuda')
   if($taskDecode -eq 'cuda'){
    if(-not $taskEvidence.fallback -or $taskEvidence.hardwareFrames -ne 0 -or $taskEvidence.softwareFrames -le 0){throw 'Expected unsupported-codec fallback was not actually observed'}
    foreach($taskContext in $taskEvidence.summaries){
     if($taskContext.decoder -ne 'ffv1' -or $taskContext.request -ne 'cuda' -or $taskContext.requestedDevice -ne '0' -or $taskContext.deviceInitStatus -ne 'unsupported-codec' -or $taskContext.hardwareFrames -ne 0 -or $taskContext.softwareFrames -le 0 -or $taskContext.downloadCount -ne 0 -or $taskContext.downloadErrors -ne 0 -or $taskContext.errors -ne 0){throw 'Incomplete or unexpected FFV1 fallback evidence'}
    }
   }
   $taskTrials+=[pscustomobject]@{kind='unsupported-codec-fallback';name=$taskName;decode=$taskDecode;project=$taskFallbackProject;evidence=$taskEvidence;performanceSample=$false}
  }
  Set-DecodeMode 'software'
  Invoke-DecodeProcess 'ffv1-compare' "$taskBin\decode-correctness.exe" @('compare',"$taskDirectory\ffv1-software-frames","$taskDirectory\ffv1-cuda-frames","$taskDirectory\ffv1-comparison.json") 30
  $taskFallbackComparison=Get-Content -LiteralPath "$taskDirectory\ffv1-comparison.json" -Raw | ConvertFrom-Json
  if(-not $taskFallbackComparison.completed -or -not $taskFallbackComparison.passed -or $taskFallbackComparison.worstRgbRmse -gt 1){throw 'Unsupported-codec fallback changed the native-size RGB output'}
  foreach($taskBound in $taskFallbackBinding){if((Get-FileHash -LiteralPath $taskBound.path -Algorithm SHA256).Hash -ne $taskBound.sha256){throw "Fallback fixture changed: $($taskBound.path)"}}
 }elseif($Mode -eq 'Full'){
  $taskGate=Get-Content -LiteralPath $taskConfig.shortDecision -Raw | ConvertFrom-Json
  if(-not $taskGate.correctnessPassed -or -not $taskGate.exportBenefitPassed){throw 'Full comparison requires short correctness and export benefit gates'}
  if(-not $taskGate.PSObject.Properties['bindingFiles'] -or -not $taskGate.bindingFiles -or @($taskGate.bindingFiles).Count -eq 0){throw 'Full decision has no snapshot bindingFiles'}
  if(($taskGate.bindingFiles | ConvertTo-Json -Depth 10 -Compress) -cne ($taskBinding.files | ConvertTo-Json -Depth 10 -Compress)){throw 'Full decision used a different snapshot'}
  foreach($taskDecode in @('software','cuda')){Invoke-DecodeExport "full-$taskDecode" $taskConfig.full $taskDecode -Verify -Deadline 1800}
 }else{
  if($Mode -eq 'StartupRegression'){Set-DecodeMode 'cuda'}else{Set-DecodeMode 'software'};$env:LOCALCUT_DECODE_DIAGNOSTIC=$null
  foreach($taskSuite in @('editor-tests','capture-tests','export-tests','still-image-tests','still-editor-tests')){
   try{Invoke-DecodeProcess $taskSuite "$taskBin\$taskSuite.exe" @('-o',"$taskDirectory\$taskSuite.txt,txt") 300
    if([IO.File]::ReadAllText("$taskDirectory\$taskSuite.txt") -notmatch 'Totals:\s+\d+ passed, 0 failed, 0 skipped'){throw "Qt suite failed: $taskSuite"}
   }catch{$taskFailures+=$_.Exception.Message}
  }
  if($taskFailures.Count){throw ($taskFailures -join [Environment]::NewLine)}
 }
 if($taskFailures.Count){throw ($taskFailures -join [Environment]::NewLine)}
 Assert-DecodeSnapshot
}catch{$taskFailure=$_.Exception.Message;Write-Host $taskFailure}
finally{
 Save-DecodeJson "$taskDirectory\summary.json" ([pscustomobject]@{mode=$Mode;primaryContext=$env:LOCALCUT_CUDA_PRIMARY_CONTEXT;job=$env:FRAMERAI_TEST_JOB_ID;account=$taskSession.Account;sid=$taskSession.UserSid;session=$taskSession.Id;success=($null -eq $taskFailure);failure=$taskFailure;processes=$taskProcesses;trials=$taskTrials})
 foreach($taskKey in $taskSaved.Keys){[Environment]::SetEnvironmentVariable($taskKey,$taskSaved[$taskKey],'Process')}
 Set-Location -LiteralPath $taskOldDirectory
}
Write-Host "Decode comparison evidence: $taskDirectory"
if($taskFailure){exit 1}
