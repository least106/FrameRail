param(
 [Parameter(Mandatory=$true)][string]$TestRoot,
 [ValidateSet('ReimportMonitor','ReimportMp4','CompressedAudioPrepare','CompressedAudioBoundary','InvalidRelocation','MixedAssetChange','ExportSourceChange','Bt601Color','PreviewColor','MixedTimeline','PreviewPcmIndex','DecodeCorrectness','DecodeShort','DecodeFull','DecodeRegression','DecodeFallback','DecodeSourcePerformance','DecodeSourceDiagnostic','DecodeSourceCorrectness','DecodeSourcePcm','DecodeSourceLongPcm','DecodeSourceHeadSeek','DecodeStartupLegacy','DecodeStartupDiagnostic','DecodeStartupBefore','DecodeStartupAfter','DecodeStartupDiagnosticAfter','DecodeStartupCorrectness','DecodeStartupFallback','DecodeStartupRegression','StillImages','StillRegression','StillAcceptance','AacShort','AacFull','AacCandidate','AacDiagnose','Mp4Diagnose','Mp4Prepare','Mp4Short','Mp4Full','Mp4FullSupplement','Mp4Playback','QualityPrepare','QualityInspect','QualityShort','QualityFull','EncoderPrepare','EncoderInspect','EncoderCalibrate','EncoderShort','EncoderFullDirect','EncoderFullGap','Probe','Smoke','Full','AppearanceDiagnostic','Appearance','AppearanceMatrix','ExportRegression','ExportChoices','ExportShort','ExportFullDirect','ExportFullGap','ExportAnalysis','ExportThreadsPrepare','ExportThreadsInspect','ExportThreadsShort','ExportThreadsFullDirect','ExportThreadsFullGap')][string]$Mode='Smoke',
 [ValidateRange(10,7200)][int]$TimeoutSeconds=1800,
 [int]$SessionId=-1,[string]$User='',[switch]$ListSessions,[string]$BuildDirectory=''
)
$ErrorActionPreference='Stop'
$taskLock=$null;$taskDir=$null
try {
 $taskRoot=[IO.Path]::GetFullPath($TestRoot)
 . "$PSScriptRoot\Test-Session.ps1"
 $taskOrigin=[Diagnostics.Process]::GetCurrentProcess().SessionId
 $taskConsole=Get-IsolatedConsoleSessionId
 $taskSessions=@(Get-IsolatedTestSessions)
 if($ListSessions){
  $taskSessions | Select-Object Id,Account,StationName,State,Protocol,Error,@{n='Eligible';e={$_.Id -gt 0 -and $_.Id -ne $taskOrigin -and $_.Id -ne $taskConsole -and $_.State -eq 0 -and $_.Protocol -eq 2 -and $_.UserSid -and -not $_.Error}} | Format-Table -AutoSize
  exit 0
 }
 $taskTarget=Select-IsolatedTestSession -Sessions $taskSessions -OriginSessionId $taskOrigin -ConsoleSessionId $taskConsole -SessionId $SessionId -User $User
 $taskLock=[IO.File]::Open("$taskRoot\.jobs\dispatch.lock",'OpenOrCreate','ReadWrite','None')
 $taskScheduler=New-Object -ComObject Schedule.Service
 $taskScheduler.Connect()
 $task=$taskScheduler.GetFolder('\').GetTask('FrameRai-IsolatedTests')
 if($task.State -in @(2,4) -or $task.GetInstances(0).Count -gt 0){throw 'A test task is already queued or running.'}
 if(-not $task.Enabled -or -not $task.Definition.Settings.AllowDemandStart){throw 'The isolated test task is disabled or cannot run on demand.'}
 if($task.Definition.Principal.RunLevel -ne 0 -or $task.Definition.Principal.LogonType -ne 3){throw 'Expected an interactive-token task at least privilege. No task settings were changed.'}
 # The registered action must read the same request root as this dispatcher.
 $taskActions=$task.Definition.Actions
 if($taskActions.Count -ne 1){throw 'Expected exactly one isolated test action.'}
 $taskAction=$taskActions.Item(1)
 $taskWorker=Join-Path $taskRoot 'Run-RemoteJob.ps1'
 $taskExpectedArgs='-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "'+$taskWorker+'"'
 if($taskAction.Type -ne 0 -or
    [IO.Path]::GetFullPath($taskAction.Path) -ne [IO.Path]::GetFullPath("$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe") -or
    $taskAction.Arguments -ne $taskExpectedArgs -or
    [IO.Path]::GetFullPath($taskAction.WorkingDirectory).TrimEnd('\') -ne $taskRoot.TrimEnd('\')){
  throw 'The registered task action does not match TestRoot. No request was dispatched or task settings changed.'
 }
 if(-not (Test-Path -LiteralPath $taskWorker -PathType Leaf)){throw "Missing worker entry: $taskWorker"}
 $taskId=[guid]::NewGuid().ToString('N')
 $taskDir=Join-Path $taskRoot ".jobs\$taskId"
 New-Item -ItemType Directory -Path $taskDir | Out-Null
 # Bind this job to the observed identity; never infer a target in the worker.
 $taskRequest=[pscustomobject]@{schemaVersion=1;id=$taskId;mode=$Mode;originSessionId=$taskOrigin;targetSessionId=$taskTarget.Id;targetUserSid=$taskTarget.UserSid;targetAccount=$taskTarget.Account;requested=(Get-Date -Format o)}
 if ($BuildDirectory) {
  . "$PSScriptRoot\IsolatedSuiteSnapshot.ps1"
  $taskSuiteHash=New-IsolatedSuiteSnapshot $taskRoot $BuildDirectory $taskId $Mode
  $taskRequest | Add-Member -NotePropertyName suiteHash -NotePropertyValue $taskSuiteHash
 }
 $taskRequest | ConvertTo-Json | Set-Content -LiteralPath "$taskDir\request.json" -Encoding UTF8
 [pscustomobject]@{id=$taskId} | ConvertTo-Json | Set-Content -LiteralPath "$taskRoot\.jobs\request.tmp" -Encoding UTF8
 Move-Item -LiteralPath "$taskRoot\.jobs\request.tmp" -Destination "$taskRoot\.jobs\request.json" -Force
 # Recheck after taking the lock; the session could have disconnected or changed user.
 $taskLive=Select-IsolatedTestSession -Sessions @(Get-IsolatedTestSessions) -OriginSessionId $taskOrigin -ConsoleSessionId (Get-IsolatedConsoleSessionId) -SessionId $taskTarget.Id -User $taskTarget.UserSid
 if($taskLive.Account -ne $taskTarget.Account){throw 'The target account changed before dispatch.'}
 # USE_SESSION_ID | USER_SID: ask Windows to use this logged-on identity and desktop.
 $null=$task.RunEx($null,12,[int]$taskTarget.Id,[string]$taskTarget.UserSid)
 Write-Host "Job $taskId -> $($taskTarget.Account), session $($taskTarget.Id); results: $taskDir"
 $taskClock=[Diagnostics.Stopwatch]::StartNew()
 while(-not (Test-Path -LiteralPath "$taskDir\result.json")){
  if($taskClock.Elapsed.TotalSeconds -ge $TimeoutSeconds){throw "Wait timed out. Task is NOT cancelled; inspect $taskDir and task state before retrying."}
  Start-Sleep -Milliseconds 500
  $task=$taskScheduler.GetFolder('\').GetTask('FrameRai-IsolatedTests')
  if($task.State -notin @(2,4) -and $task.GetInstances(0).Count -eq 0 -and $taskClock.Elapsed.TotalSeconds -gt 10 -and -not (Test-Path -LiteralPath "$taskDir\result.json")){
   throw "Task stopped without a result. Scheduler result: $($task.LastTaskResult); job: $taskDir"
  }
 }
 if(Test-Path -LiteralPath "$taskDir\output.txt"){Get-Content -LiteralPath "$taskDir\output.txt"}
 $taskResult=Get-Content -LiteralPath "$taskDir\result.json" -Raw | ConvertFrom-Json
 if($taskResult.id -ne $taskId -or $taskResult.mode -ne $Mode -or $taskResult.session -ne $taskTarget.Id -or $taskResult.userSid -ne $taskTarget.UserSid -or $null -eq $taskResult.exitCode){throw "Result identity mismatch; do not count this job as passed: $taskDir"}
 if ($BuildDirectory -and $taskResult.exitCode -eq 0) {
  Assert-IsolatedSuiteResults $taskRoot $taskId $Mode $taskSuiteHash
 }
 $taskResult | Format-List
 exit ([int]$taskResult.exitCode)
} catch {
 if($taskDir){[pscustomobject]@{error=$_.Exception.Message;time=(Get-Date -Format o)} | ConvertTo-Json | Set-Content -LiteralPath "$taskDir\dispatch-error.json" -Encoding UTF8}
 Write-Error $_ -ErrorAction Continue
 exit 1
} finally {if($taskLock){$taskLock.Dispose()}}
