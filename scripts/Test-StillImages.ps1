param([ValidateSet('Images','Regression','Acceptance')][string]$Mode='Regression')
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskSession=Assert-IsolatedTestSession
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBin=Join-Path $ProjectRoot '.deps\build\session'
$taskManifest=Join-Path $ProjectRoot '.deps\still-images-deployment.json'
$taskBinding=[IO.File]::ReadAllText($taskManifest) | ConvertFrom-Json
$taskDirectory=Join-Path $ProjectRoot ('.deps\still-images\'+$env:FRAMERAI_TEST_JOB_ID)
if(Test-Path -LiteralPath $taskDirectory){throw 'This still-image test directory already exists'}
New-Item -ItemType Directory -Path $taskDirectory | Out-Null
$taskProcesses=@();$taskTrials=@();$taskFailure=$null;$taskFixtureFiles=@()
if(-not $taskBinding.files -or @($taskBinding.files).Count -eq 0){throw 'Empty deployment snapshot'}
$taskSavedAudio=$env:SDL_AUDIODRIVER;$taskSavedFixtures=$env:LOCALCUT_STILL_DIR
$taskOldDirectory=Get-Location
function Write-StillJson([string]$Path,$Value){
 $Value | ConvertTo-Json -Depth 40 | Set-Content -LiteralPath $Path -Encoding UTF8
}
function Assert-StillSnapshot {
 foreach($taskBound in @($taskBinding.files)+@($script:taskFixtureFiles)){
  if([string]$taskBound.sha256 -notmatch '^[a-fA-F0-9]{64}$'){throw 'Invalid snapshot digest'}
  if((Get-FileHash -LiteralPath $taskBound.path -Algorithm SHA256).Hash -ne $taskBound.sha256){throw "Test snapshot changed: $($taskBound.path)"}
 }
}
function Invoke-StillProcess([string]$Name,[string]$Exe,[string[]]$Arguments,[int]$Seconds){
 $null=Assert-IsolatedTestSession
 Assert-StillSnapshot
 $taskLogs=Join-Path $taskDirectory $Name
 if(Test-Path -LiteralPath $taskLogs){throw "Process log already exists: $Name"}
 New-Item -ItemType Directory -Path $taskLogs | Out-Null
 $taskArgs=@($Arguments | ForEach-Object {
  if($_.Contains('"') -or $_.EndsWith('\')){throw 'Unsupported test argument quoting'}
  '"'+$_+'"'
 })
 $taskProcess=$null;$taskCode=1;$taskError=$null;$taskWatch=[Diagnostics.Stopwatch]::StartNew()
 try{
  $taskStart=@{FilePath=$Exe;WorkingDirectory=$ProjectRoot;WindowStyle='Hidden';PassThru=$true;RedirectStandardOutput="$taskLogs\stdout.txt";RedirectStandardError="$taskLogs\stderr.txt"}
  # Qt interaction tests explicitly show windows on the isolated desktop.
  # SW_HIDE would override Qt's first show(); retain the parent's hidden console.
  if($Exe.StartsWith($taskBin+'\',[StringComparison]::OrdinalIgnoreCase)){$taskStart.Remove('WindowStyle');$taskStart.NoNewWindow=$true}
  if($taskArgs.Count){$taskStart.ArgumentList=$taskArgs}
  $taskProcess=Start-Process @taskStart
  [void]$taskProcess.Handle
  while(-not $taskProcess.WaitForExit(1000)){
   if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskCode=124;throw "Process timeout: $Name"}
  }
  $taskCode=$taskProcess.ExitCode
  if($null -eq $taskCode){throw 'Process returned no exit code'}
 }catch{$taskError=$_.Exception.Message}
 finally{
  if($taskProcess){
   try{if(-not $taskProcess.HasExited){
    $taskKiller=Start-Process -FilePath "$env:SystemRoot\System32\taskkill.exe" -ArgumentList @('/PID',[string]$taskProcess.Id,'/T','/F') -WindowStyle Hidden -PassThru -RedirectStandardOutput "$taskLogs\cleanup.txt" -RedirectStandardError "$taskLogs\cleanup-error.txt"
    try{if(-not $taskKiller.WaitForExit(10000)){$taskKiller.Kill();throw 'Owned process tree cleanup timed out'}}finally{$taskKiller.Dispose()}
    if(-not $taskProcess.WaitForExit(10000)){throw 'Unable to stop owned test process tree'}
   }}
   catch{$taskCode=1;$taskError="Cleanup failed: "+$_.Exception.Message}
   finally{$taskProcess.Dispose()}
  }
  $taskWatch.Stop()
  $taskRecord=[pscustomobject]@{name=$Name;exe=$Exe;sha256=(Get-FileHash -LiteralPath $Exe).Hash;arguments=$Arguments;exitCode=$taskCode;error=$taskError;seconds=$taskWatch.Elapsed.TotalSeconds;session=$taskSession.Id;account=$taskSession.Account;logs=$taskLogs}
  $script:taskProcesses+=$taskRecord
  Write-StillJson "$taskLogs\result.json" $taskRecord
 }
 Write-Host "$Name : exit $taskCode"
 if($taskError -or $taskCode -ne 0){throw "Failed $Name : $taskError (exit $taskCode); logs: $taskLogs"}
}
function Invoke-StillQt([string]$Name,[int]$Seconds=180){
 $taskReport=Join-Path $taskDirectory ($Name+'.txt')
 Invoke-StillProcess $Name "$taskBin\$Name.exe" @('-o',"$taskReport,txt") $Seconds
 $taskText=[IO.File]::ReadAllText($taskReport)
 if($taskText -notmatch 'Totals:\s+\d+ passed, 0 failed, 0 skipped'){throw "Missing successful Qt summary: $Name"}
}
try{
 Set-Location -LiteralPath $ProjectRoot
 $env:SDL_AUDIODRIVER='dummy';$env:LOCALCUT_STILL_DIR=Join-Path $taskDirectory 'fixtures'
 Assert-StillSnapshot
 Copy-Item -LiteralPath $taskManifest -Destination "$taskDirectory\deployment.json"
 Write-StillJson "$taskDirectory\plan.json" ([pscustomobject]@{mode=$Mode;job=$env:FRAMERAI_TEST_JOB_ID;account=$taskSession.Account;userSid=$taskSession.UserSid;session=$taskSession.Id;maxPictureRmse=8;maxPcmNormalized=.12;maxSilenceAbsolute=.00001;identifiableLagSamples=0;note='Short fixtures only; original-position stereo comparison, full frame count and full decode. No long-film performance claim.'})
 if($Mode -eq 'Images'){
  Invoke-StillQt 'still-image-tests' 240
  Invoke-StillQt 'still-editor-tests' 240
 }elseif($Mode -eq 'Regression'){
  Invoke-StillProcess 'fixtures' "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\New-PrototypeFixtures.ps1",'-RealSource',$taskBinding.realSource) 180
  Invoke-StillProcess 'media-tests' "$taskBin\media-tests.exe" @("$ProjectRoot\.deps\prototype") 180
  $taskQtFailures=@()
  foreach($taskName in @('model-tests','timeline-tests','editor-tests','capture-tests','range-display-tests','range-editor-tests','export-tests','still-image-tests','still-editor-tests')){
   # Suites use separate processes. Preserve every failure and finish independent
   # checks so one old assertion cannot hide later regression results.
   try{Invoke-StillQt $taskName 300}catch{$taskQtFailures+=$_.Exception.Message;Write-Host $_.Exception.Message}
  }
  if($taskQtFailures.Count){throw ($taskQtFailures -join [Environment]::NewLine)}
 }else{
  Invoke-StillQt 'still-image-tests' 240
  $taskFixturePaths=@(Get-ChildItem -LiteralPath $env:LOCALCUT_STILL_DIR -File -Recurse | ForEach-Object {$_.FullName})
  foreach($taskProjectName in @('image-only','single-frame','mixed')){
   $taskFixtureProject=[IO.File]::ReadAllText((Join-Path $env:LOCALCUT_STILL_DIR ($taskProjectName+'.json'))) | ConvertFrom-Json
   foreach($taskAsset in $taskFixtureProject.assets){
    $taskFixturePaths += [IO.Path]::GetFullPath([IO.Path]::Combine($env:LOCALCUT_STILL_DIR,[string]$taskAsset.path))
   }
  }
  $taskFixtureFiles=@($taskFixturePaths | Sort-Object -Unique | ForEach-Object {[pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash}})
  Write-StillJson "$taskDirectory\fixture-snapshot.json" $taskFixtureFiles
  $taskProfiles=@(
   @{name='image-only-mkv';project='image-only';codec='libx264';container='mkv'},
   @{name='image-only-mp4';project='image-only';codec='libx264';container='mp4'},
   @{name='mixed-mkv';project='mixed';codec='libx264';container='mkv'},
   @{name='mixed-mp4';project='mixed';codec='libx264';container='mp4'},
   @{name='mixed-nvenc-mp4';project='mixed';codec='h264_nvenc';container='mp4'},
   @{name='single-frame-mp4';project='single-frame';codec='libx264';container='mp4'},
   @{name='range-mp4';project='mixed';codec='libx264';container='mp4';start=17;end=83}
  )
  foreach($taskProfile in $taskProfiles){
   $taskProject=Join-Path $env:LOCALCUT_STILL_DIR ($taskProfile.project+'.json')
   $taskProjectData=[IO.File]::ReadAllText($taskProject) | ConvertFrom-Json
   $taskEnd=0;foreach($taskClip in $taskProjectData.clips){$taskEnd=[Math]::Max($taskEnd,([int]$taskClip.start+[int]$taskClip.duration))}
   $taskBegin=0;if($taskProfile.ContainsKey('start')){$taskBegin=$taskProfile.start;$taskEnd=$taskProfile.end}
   $taskName=$taskProfile.name;$taskOutput=Join-Path $taskDirectory ($taskName+'.'+$taskProfile.container)
   $taskResult=Join-Path $taskDirectory ($taskName+'-result.json')
   Invoke-StillProcess $taskName "$taskBin\export-benchmark.exe" @('run',$taskProject,$taskOutput,$taskResult,'300','--codec',$taskProfile.codec,'--quality','current','--container',$taskProfile.container,'--start',"$taskBegin",'--end',"$taskEnd") 330
   $taskRun=[IO.File]::ReadAllText($taskResult) | ConvertFrom-Json
   if($taskRun.error -or $taskRun.harnessTimeout -or -not (Test-Path -LiteralPath $taskOutput)){throw "Export did not succeed: $taskName"}
   $taskDiagnostic=[IO.File]::ReadAllText($taskRun.diagnostic) | ConvertFrom-Json
   if($taskDiagnostic.status -ne 'success' -or $taskDiagnostic.settings.audioBitrate -ne 320000 -or $taskDiagnostic.totalMs -ne $taskDiagnostic.phaseSumMs){throw "Incomplete export diagnostic: $taskName"}
   if($taskDiagnostic.settings.vcodec -ne $taskProfile.codec -or $taskDiagnostic.settings.container -ne $taskProfile.container -or $taskDiagnostic.range[0] -ne $taskBegin -or $taskDiagnostic.range[1] -ne $taskEnd){throw "Export settings/range mismatch: $taskName"}
   $taskVideo=@($taskDiagnostic.outputProbe.streams | Where-Object codec_type -eq 'video')
   if($taskVideo.Count -ne 1 -or [int]$taskVideo[0].nb_read_frames -ne ($taskEnd-$taskBegin)){throw "Wrong video frame count: $taskName"}
   foreach($taskPhase in @('frame_count','decode_check','commit')){
    $taskPhases=@($taskDiagnostic.phases | Where-Object name -eq $taskPhase)
    if($taskPhases.Count -ne 1 -or $taskPhases[0].result -ne 'complete'){throw "Missing completed $taskPhase"}
   }
   $taskCompare=Join-Path $taskDirectory ($taskName+'-comparison.json')
   Invoke-StillProcess ($taskName+'-compare') "$taskBin\verify-export.exe" @($taskProject,$taskOutput,"$taskBegin","$taskEnd",$taskCompare,'--strict-audio','--frames-dir',"$taskDirectory\$taskName-frames",'--audio-evidence-dir',"$taskDirectory\$taskName-pcm") 180
   $taskReport=[IO.File]::ReadAllText($taskCompare) | ConvertFrom-Json
   if($taskReport.pictureTolerancePassed -ne $true -or $taskReport.audioComparisonPassed -ne $true -or $taskReport.audioComparisonShiftSamples -ne 0){throw "Picture or original-position audio gate failed: $taskName"}
   if($taskName -eq 'mixed-mp4'){
    # Keep the dense numeric comparison above. Also save every edit/effect edge
    # for visual review, including transparent overlay frames 74/75/104/105.
    Invoke-StillProcess ($taskName+'-visual') "$taskBin\verify-export.exe" @($taskProject,$taskOutput,"$taskBegin","$taskEnd","$taskDirectory\mixed-visual.json",'--sparse-pictures','--strict-audio','--frames-dir',"$taskDirectory\mixed-visual-frames") 180
   }
   $taskTrials+=[pscustomobject]@{name=$taskName;project=$taskProject;projectSha256=(Get-FileHash -LiteralPath $taskProject).Hash;output=$taskOutput;frames=($taskEnd-$taskBegin);result=$taskResult;diagnostic=$taskRun.diagnostic;comparison=$taskCompare;worstRgbRmse=$taskReport.worstRgbRmse;worstAudioRmse=$taskReport.zeroOffsetWorstNormalizedRmse}
  }
 }
 Assert-StillSnapshot
}catch{$taskFailure=$_.Exception.Message;Write-Host $taskFailure}
finally{
 Write-StillJson "$taskDirectory\summary.json" ([pscustomobject]@{mode=$Mode;job=$env:FRAMERAI_TEST_JOB_ID;account=$taskSession.Account;userSid=$taskSession.UserSid;session=$taskSession.Id;success=($null -eq $taskFailure);failure=$taskFailure;processes=$taskProcesses;trials=$taskTrials})
 $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:LOCALCUT_STILL_DIR=$taskSavedFixtures
 Set-Location -LiteralPath $taskOldDirectory
}
Write-Host "Still-image evidence: $taskDirectory"
if($taskFailure){exit 1}

