param(
    [ValidateSet('Diagnose','Candidate')][string]$Mode='Diagnose',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/aac-export-config.json'
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskSessionContext=Assert-IsolatedTestSession
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskConfigPath=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$Configuration))
$taskConfig=[IO.File]::ReadAllText($taskConfigPath) | ConvertFrom-Json
$taskRequestedBitrate=192000;$taskCandidateCount=0
$taskPurpose='AAC actual-input diagnosis only; no gate or product configuration is changed'
$taskExperiment=$null;$taskSnapshot=$null;$taskProcesses=@();$taskCases=@();$taskCleanupUnsafe=$false
$taskSavedAudio=$env:SDL_AUDIODRIVER;$taskSavedScale=$env:QT_SCALE_FACTOR
$taskSavedTapDirectory=$env:FRAMERAI_AAC_TAP_DIRECTORY;$taskSavedTapSamples=$env:FRAMERAI_AAC_TAP_SAMPLES

function Save-AacJson([string]$Path,$Value) {
    $taskTemporary=$Path+'.tmp'
    $taskText=ConvertTo-Json -InputObject $Value -Depth 40
    [IO.File]::WriteAllText($taskTemporary,$taskText,(New-Object Text.UTF8Encoding($true)))
    Move-Item -LiteralPath $taskTemporary -Destination $Path -Force
}
function Get-AacFile([string]$Path) {
    if(-not [IO.Path]::IsPathRooted($Path) -or -not (Test-Path -LiteralPath $Path -PathType Leaf)){throw "Missing absolute evidence file: $Path"}
    [pscustomobject]@{path=[IO.Path]::GetFullPath($Path);bytes=(Get-Item -LiteralPath $Path).Length;sha256=(Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash}
}
function Assert-AacFile($Evidence) {
    if(-not $Evidence -or [string]$Evidence.sha256 -notmatch '^[a-fA-F0-9]{64}$'){throw 'Expected a path and SHA256 evidence binding'}
    $taskFile=Get-AacFile ([string]$Evidence.path)
    if($taskFile.sha256 -ne $Evidence.sha256){throw "Evidence changed: $($taskFile.path)"}
    return $taskFile
}
function Assert-AacSnapshot {
    if(-not $script:taskSnapshot){throw 'AAC snapshot is missing'}
    foreach($taskFile in $script:taskSnapshot.files){[void](Assert-AacFile $taskFile)}
    foreach($taskSource in $script:taskSnapshot.sources){
        $taskItem=Get-Item -LiteralPath $taskSource.path
        if($taskItem.Length -ne $taskSource.bytes -or [Math]::Abs(($taskItem.LastWriteTimeUtc-([DateTimeOffset]$taskSource.modifiedUtc).UtcDateTime).TotalMilliseconds) -ge 1){throw "Source metadata changed: $($taskSource.path)"}
    }
}
function Invoke-AacProcess([string]$Name,[string]$Exe,[string[]]$Arguments,[int]$Seconds) {
    [void](Assert-IsolatedTestSession)
    Assert-AacSnapshot
    if($script:taskCleanupUnsafe){throw 'A previous process did not stop safely; no next process is permitted'}
    if($Seconds -le 0 -or $Seconds -gt 330){throw 'Invalid AAC diagnostic process budget'}
    if($Exe -notin @("$taskBuildDir\export-benchmark.exe","$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe","$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe")){throw 'Unsupported diagnostic executable'}
    if($Name -notmatch '^[a-zA-Z0-9-]+$'){throw 'Invalid process name'}
    $taskDirectory=Join-Path $taskExperiment $Name
    if(Test-Path -LiteralPath $taskDirectory){throw "Output directory already exists: $taskDirectory"}
    New-Item -ItemType Directory -Path $taskDirectory | Out-Null
    $taskHash=(Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash
    $taskArguments=@($Arguments | ForEach-Object {
        if($_.Contains('"') -or $_.EndsWith('\')){throw 'Unsupported quote or trailing slash in test argument'}
        '"'+$_+'"'
    })
    $taskClock=[Diagnostics.Stopwatch]::StartNew();$taskProcess=$null;$taskExit=1;$taskFailure=$null;$taskCleanupError=$null;$taskTimedOut=$false
    try {
        # export-benchmark owns its worker job; ffmpeg/ffprobe have no child processes.
        $taskProcess=Start-Process -FilePath $Exe -ArgumentList $taskArguments -WorkingDirectory $ProjectRoot -NoNewWindow -PassThru -RedirectStandardOutput "$taskDirectory\stdout.txt" -RedirectStandardError "$taskDirectory\stderr.txt"
        [void]$taskProcess.Handle
        while(-not $taskProcess.WaitForExit(250)){
            if($taskClock.Elapsed.TotalSeconds -gt $Seconds){$taskTimedOut=$true;break}
        }
        if(-not $taskTimedOut){$taskExit=$taskProcess.ExitCode;if($null -eq $taskExit){throw 'Process returned no exit code'}}
    } catch {$taskFailure=$_.Exception.Message}
    finally {
        if($taskProcess){
            try {if(-not $taskProcess.HasExited){$taskProcess.Kill();if(-not $taskProcess.WaitForExit(10000)){throw "Unable to stop PID $($taskProcess.Id)"}}}
            catch {$taskCleanupError=$_.Exception.Message;$script:taskCleanupUnsafe=$true}
            finally {$taskProcess.Dispose()}
        }
        $taskClock.Stop()
        if($taskTimedOut){$taskExit=124}elseif($taskFailure -or $taskCleanupError){$taskExit=1}
        $taskRecord=[pscustomobject]@{name=$Name;exe=$Exe;arguments=$Arguments;seconds=$taskClock.Elapsed.TotalSeconds;budgetSeconds=$Seconds;exitCode=$taskExit;timedOut=$taskTimedOut;error=$taskFailure;cleanupError=$taskCleanupError;binarySha256=$taskHash;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSessionContext.Id;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;logs=$taskDirectory}
        $script:taskProcesses+=$taskRecord
        Save-AacJson "$taskDirectory\result.json" $taskRecord
    }
    Write-Host "$Name : exit $taskExit; logs: $taskDirectory"
    if($taskExit -ne 0){throw "Failed $Name; $taskFailure $taskCleanupError"}
}
function Read-AacTap([string]$Directory,[int]$SampleLimit) {
    $taskPcm=@(Get-ChildItem -LiteralPath $Directory -File -Filter 'aac-input-*.f32le')
    $taskMeta=@(Get-ChildItem -LiteralPath $Directory -File -Filter 'aac-input-*.jsonl')
    if($taskPcm.Count -ne 1 -or $taskMeta.Count -ne 1 -or $taskPcm[0].BaseName -ne $taskMeta[0].BaseName){throw 'Expected exactly one matching AAC tap PCM/metadata pair'}
    $taskEvents=@([IO.File]::ReadAllLines($taskMeta[0].FullName) | ForEach-Object {$_ | ConvertFrom-Json})
    $taskContexts=@($taskEvents | Where-Object {$_.event -eq 'context'})
    $taskSummaries=@($taskEvents | Where-Object {$_.event -eq 'summary'})
    if($taskContexts.Count -ne 1 -or $taskSummaries.Count -ne 1){throw 'AAC tap context or final summary is missing'}
    $taskContext=$taskContexts[0];$taskSummary=$taskSummaries[0]
    if($taskContext.schemaVersion -ne 1 -or $taskContext.codec -ne 'aac' -or $taskContext.sampleFormat -ne 'fltp' -or $taskContext.sampleRate -ne 48000 -or $taskContext.channels -ne 2 -or $taskContext.bitRate -ne 192000 -or $taskContext.threadCount -notin @(1,2) -or $taskContext.sampleLimit -ne $SampleLimit){throw 'AAC input context differs from the fixed baseline'}
    if(-not $taskSummary.closed -or $taskSummary.captureFailed -or -not $taskSummary.dataFlushed -or $taskSummary.sendFailures -ne 0){throw 'AAC tap did not close cleanly'}
    if($taskSummary.capturedSamples -ne [Math]::Min([long]$taskSummary.inputSamples,[long]$SampleLimit) -or $taskSummary.capturedBytes -ne 8*[long]$taskSummary.capturedSamples -or $taskPcm[0].Length -ne $taskSummary.capturedBytes){throw 'AAC tap byte/sample count mismatch'}
    if(@($taskEvents | Where-Object {$_.event -eq 'send' -and $_.result -lt 0}).Count){throw 'AAC input send failed'}
    $taskOptions=@($taskEvents | Where-Object {$_.event -eq 'option'})
    foreach($taskName in @('aac_coder','aac_ms','aac_is','aac_pns','aac_tns')){
        $taskOption=@($taskOptions | Where-Object {$_.name -eq $taskName})
        if($taskOption.Count -ne 1 -or -not $taskOption[0].available){throw "Missing actual AAC option: $taskName"}
        $taskAllowed=if($taskName -eq 'aac_coder'){@(0,1,2)}elseif($taskName -eq 'aac_ms'){@(-1,0,1)}else{@(0,1)}
        if([int]$taskOption[0].value -notin $taskAllowed){throw "Unsupported actual AAC option: $taskName"}
    }
    # No arbitrary option names or values from the tap are passed to ffmpeg.
    [pscustomobject]@{pcm=(Get-AacFile $taskPcm[0].FullName);metadata=(Get-AacFile $taskMeta[0].FullName);context=$taskContext;options=$taskOptions;summary=$taskSummary}
}
function Get-AacPrivateArguments($Options) {
    $taskArguments=@()
    foreach($taskName in @('aac_coder','aac_ms','aac_is','aac_pns','aac_tns')){
        $taskOption=@($Options | Where-Object {$_.name -eq $taskName})
        if($taskOption.Count -ne 1 -or -not $taskOption[0].available){throw "Missing actual AAC option: $taskName"}
        $taskPair=@(( '-'+$taskName),[string]$taskOption[0].value)
        if($taskPair.Count -ne 2 -or $taskPair[0] -ne ('-'+$taskName) -or $taskPair[1] -notmatch '^-?\d+$'){throw 'AAC option/value must be exactly two separate arguments'}
        $taskArguments+=$taskPair
    }
    return $taskArguments
}
function Read-AacCaptureCase($Case) {
    [void](Assert-AacFile $taskConfig.captureSnapshot)
    [void](Assert-AacFile $Case.captureCase)
    $taskCaptured=[IO.File]::ReadAllText($Case.captureCase.path) | ConvertFrom-Json
    $taskCapturedSnapshot=[IO.File]::ReadAllText($taskConfig.captureSnapshot.path) | ConvertFrom-Json
    $taskExpectedFrames=if($Case.name -eq 'mixed31'){930}else{60}
    $taskExpectedSamples=if($Case.name -eq 'mixed31'){1488896}else{96000}
    if($taskCaptured.name -ne $Case.name -or $taskCaptured.range.Count -ne 2 -or $taskCaptured.range[0] -ne 0 -or $taskCaptured.range[1] -ne $taskExpectedFrames -or $taskCaptured.dispatchJobId -ne $taskCapturedSnapshot.dispatchJobId){throw 'Captured case identity/range does not match the fixed diagnostic case'}
    $taskCaptureRoot=[IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($taskConfig.captureSnapshot.path))
    if([IO.Path]::GetFullPath($Case.captureCase.path) -ne (Join-Path $taskCaptureRoot ($Case.name+'\case.json'))){throw 'Capture case is not in its bound snapshot directory'}
    foreach($taskKey in @('project','referencePcm','actualPcm','baselineDiagnostic')){
        if($taskCaptured.inputEvidence.$taskKey.path -ne $Case.$taskKey.path -or $taskCaptured.inputEvidence.$taskKey.sha256 -ne $Case.$taskKey.sha256){throw "Captured original evidence does not match: $taskKey"}
    }
    foreach($taskFile in @($taskCaptured.output,$taskCaptured.diagnostic,$taskCaptured.tap.pcm,$taskCaptured.tap.metadata)){[void](Assert-AacFile $taskFile)}
    $taskTap=Read-AacTap ([IO.Path]::GetDirectoryName($taskCaptured.tap.pcm.path)) $taskExpectedSamples
    if($taskTap.pcm.sha256 -ne $taskCaptured.tap.pcm.sha256 -or $taskTap.metadata.sha256 -ne $taskCaptured.tap.metadata.sha256){throw 'Captured AAC tap changed'}
    return $taskCaptured
}
function Invoke-AacCase($Case) {
    $taskFrames=if($Case.name -eq 'mixed31'){930}else{60}
    $taskSamples=if($Case.name -eq 'mixed31'){1488896}else{96000}
    $taskCaseDir=Join-Path $taskExperiment $Case.name
    New-Item -ItemType Directory -Path $taskCaseDir | Out-Null
    $taskTapDir=Join-Path $taskCaseDir 'tap'
    if(-not $Case.captureCase){New-Item -ItemType Directory -Path $taskTapDir | Out-Null}
    $taskOutput=Join-Path $taskCaseDir 'baseline.mp4';$taskRunner=Join-Path $taskCaseDir 'export-result.json'
    $taskRecord=[ordered]@{name=$Case.name;status='failed';diagnosticOnly=$true;independentAudioBitrate=$taskRequestedBitrate;range=@(0,$taskFrames);inputEvidence=$Case;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;error=$null}
    try {
        if($Case.captureCase){
            $taskCaptured=Read-AacCaptureCase $Case
            $taskOutput=$taskCaptured.output.path;$taskTapDir=[IO.Path]::GetDirectoryName($taskCaptured.tap.pcm.path)
            $taskRunnerValue=[pscustomobject]@{diagnostic=$taskCaptured.diagnostic.path;harnessTimeout=$false;error=$null;diagnosticWarning=$null}
            $taskRecord.reusedCapture=Get-AacFile $Case.captureCase.path;$taskRecord.captureSnapshot=Get-AacFile $taskConfig.captureSnapshot.path
            $taskRecord.captureDispatchJobId=$taskCaptured.dispatchJobId
        }else{
            $env:FRAMERAI_AAC_TAP_DIRECTORY=$taskTapDir;$env:FRAMERAI_AAC_TAP_SAMPLES=[string]$taskSamples
            try {Invoke-AacProcess ($Case.name+'-export') "$taskBuildDir\export-benchmark.exe" @('run',$Case.project.path,$taskOutput,$taskRunner,'300','--codec','libx264','--quality','current','--container','mp4','--start','0','--end',[string]$taskFrames) 330}
            finally {$env:FRAMERAI_AAC_TAP_DIRECTORY=$taskSavedTapDirectory;$env:FRAMERAI_AAC_TAP_SAMPLES=$taskSavedTapSamples}
            $taskRunnerValue=[IO.File]::ReadAllText($taskRunner) | ConvertFrom-Json
        }
        $taskDiagnostic=[IO.File]::ReadAllText($taskRunnerValue.diagnostic) | ConvertFrom-Json
        $taskRecord.taskId=$taskDiagnostic.taskId;$taskRecord.diagnostic=Get-AacFile $taskRunnerValue.diagnostic
        if($taskDiagnostic.status -ne 'success' -or $taskDiagnostic.workerExit.code -ne 0 -or $taskDiagnostic.workerExit.crashed -or $taskRunnerValue.harnessTimeout -or $taskRunnerValue.error -or $taskRunnerValue.diagnosticWarning){throw 'Diagnostic export did not complete successfully'}
        $taskVideo=@($taskDiagnostic.outputProbe.streams | Where-Object {$_.codec_type -eq 'video'})
        if($taskVideo.Count -ne 1 -or [int]$taskVideo[0].nb_read_frames -ne $taskFrames -or @($taskDiagnostic.phases | Where-Object {$_.name -eq 'decode_check' -and $_.result -eq 'complete'}).Count -ne 1){throw 'Diagnostic frame count/decode check missing'}
        $taskRecord.output=Get-AacFile $taskOutput;$taskRecord.settings=$taskDiagnostic.settings;$taskRecord.workerConfiguration=$taskDiagnostic.workerConfiguration;$taskRecord.outputTimingEvidence=$taskDiagnostic.outputTimingEvidence
        $taskRecord.workerStartContext=$taskDiagnostic.workerStartContext;$taskRecord.workerFirstFrameContext=$taskDiagnostic.workerFirstFrameContext;$taskRecord.workerEncodedContext=$taskDiagnostic.workerEncodedContext
        $taskTap=Read-AacTap $taskTapDir $taskSamples;$taskRecord.tap=$taskTap
        $taskIndependent=Join-Path $taskCaseDir 'input-aac.m4a';$taskDecoded=Join-Path $taskCaseDir 'input-roundtrip.f32le';$taskActual=Join-Path $taskCaseDir 'baseline-decoded.f32le'
        $taskEncodeArgs=@('-nostdin','-v','verbose','-f','f32le','-ar','48000','-ac','2','-i',$taskTap.pcm.path,'-vn','-c:a','aac','-b:a',[string]$taskRequestedBitrate,'-threads:a','2','-ar','48000','-ac','2','-sample_fmt','fltp')
        if($null -eq $taskTap.context.bitRateTolerance -or [long]$taskTap.context.bitRateTolerance -lt 0 -or [long]$taskTap.context.bitRateTolerance -gt [int]::MaxValue){throw 'Missing or invalid actual AAC bitrate tolerance'}
        $taskEncodeArgs+=@('-bt:a',[string]$taskTap.context.bitRateTolerance)
        $taskEncodeArgs+=@(Get-AacPrivateArguments $taskTap.options)
        if($taskTap.context.globalQuality -ne 0 -or $taskTap.context.cutoff -ne 0){throw 'Unexpected quality/cutoff requires an explicit same-condition diagnostic plan'}
        if($taskTap.context.profile -notin @(-99,1) -or $taskTap.context.flags -notin @(0,4194304) -or $taskTap.context.flags2 -ne 0){throw 'Unexpected AAC profile/flags require an explicit same-condition diagnostic plan'}
        if($taskTap.context.profile -eq 1){$taskEncodeArgs+=@('-profile:a','aac_low')}
        $taskEncodeArgs+=$taskIndependent
        Invoke-AacProcess ($Case.name+'-independent-encode') "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" $taskEncodeArgs 60
        Invoke-AacProcess ($Case.name+'-independent-decode') "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-nostdin','-v','error','-i',$taskIndependent,'-map','0:a:0','-vn','-f','f32le','-acodec','pcm_f32le','-ar','48000','-ac','2',$taskDecoded) 60
        Invoke-AacProcess ($Case.name+'-actual-decode') "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-nostdin','-v','error','-i',$taskOutput,'-map','0:a:0','-vn','-f','f32le','-acodec','pcm_f32le','-ar','48000','-ac','2',$taskActual) 60
        Invoke-AacProcess ($Case.name+'-independent-probe') "$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe" @('-v','error','-show_streams','-show_format','-of','json',$taskIndependent) 15
        $taskRecord.independentAac=Get-AacFile $taskIndependent;$taskRecord.independentDecoded=Get-AacFile $taskDecoded;$taskRecord.actualDecoded=Get-AacFile $taskActual
        $taskRecord.independentArguments=$taskEncodeArgs;$taskRecord.status='collected'
    } catch {$taskRecord.error=$_.Exception.Message}
    finally {
        # Keep task identity and partial tap files even if collection fails.
        if(-not $taskRecord.taskId -and (Test-Path -LiteralPath $taskRunner)){
            try {$taskRecovered=[IO.File]::ReadAllText($taskRunner) | ConvertFrom-Json;$taskRecord.diagnostic=Get-AacFile $taskRecovered.diagnostic;$taskRecord.taskId=([IO.File]::ReadAllText($taskRecovered.diagnostic) | ConvertFrom-Json).taskId}catch{$taskRecord.recoveryError=$_.Exception.Message}
        }
        try {$taskRecord.files=@(Get-ChildItem -LiteralPath $taskCaseDir -Recurse -File | ForEach-Object {Get-AacFile $_.FullName})}
        catch {$taskRecord.fileCollectionError=$_.Exception.Message;$taskRecord.status='failed'}
        $script:taskCases+=[pscustomobject]$taskRecord
        Save-AacJson "$taskCaseDir\case.json" ([pscustomobject]$taskRecord)
        Save-AacJson "$taskExperiment\summary.json" ([pscustomobject]@{schemaVersion=1;purpose=$taskPurpose;mode=$Mode;independentAudioBitrate=$taskRequestedBitrate;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;cases=@($script:taskCases);processes=@($script:taskProcesses)})
    }
}

try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1'
    if($taskConfig.schemaVersion -ne 1 -or $taskConfig.pluginSha256 -notmatch '^[a-fA-F0-9]{64}$' -or @($taskConfig.cases).Count -ne 2){throw 'Expected schema1, diagnostic plugin SHA256, and exactly two fixed cases'}
    if(@($taskConfig.cases | Where-Object {$_.name -eq 'mixed31'}).Count -ne 1 -or @($taskConfig.cases | Where-Object {$_.name -eq 'fullHead'}).Count -ne 1){throw 'Expected mixed31 and fullHead exactly once'}
    $taskExperiment=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,[string]$taskConfig.directory))
    $taskAllowedRoot=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,'.deps/aac-export')).TrimEnd('\')+'\'
    if(-not $taskExperiment.StartsWith($taskAllowedRoot,[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $taskExperiment)){throw 'AAC diagnosis requires a new directory under .deps/aac-export'}
    $taskFiles=@();$taskSources=@()
    $taskCaptureCount=@($taskConfig.cases | Where-Object {$_.captureCase}).Count
    if(($taskCaptureCount -ne 0 -and $taskCaptureCount -ne 2) -or (($taskCaptureCount -eq 2) -ne [bool]$taskConfig.captureSnapshot)){throw 'Replay requires both fixed capture cases and one bound captureSnapshot'}
    if($taskCaptureCount -eq 2){$taskFiles+=Assert-AacFile $taskConfig.captureSnapshot}
    if($Mode -eq 'Candidate'){
        if($taskCaptureCount -ne 2 -or $taskConfig.candidateBitrate -notin @(256000,320000)){throw 'Candidate requires both existing captures and bitrate256000 or320000 only'}
        $taskFiles+=Assert-AacFile $taskConfig.candidatePlan
        $taskFiles+=Assert-AacFile $taskConfig.baselineReplay
        $taskPlan=[IO.File]::ReadAllText($taskConfig.candidatePlan.path) | ConvertFrom-Json
        $taskReplay=[IO.File]::ReadAllText($taskConfig.baselineReplay.path) | ConvertFrom-Json
        if($taskPlan.schemaVersion -ne 1 -or $taskPlan.baselineBitrate -ne 192000 -or $taskPlan.variable -ne 'audioBitrate' -or (@($taskPlan.candidates) -join ',') -ne '256000,320000' -or $taskPlan.baselineReplay.sha256 -ne $taskConfig.baselineReplay.sha256 -or $taskPlan.baselineReplay.path -ne $taskConfig.baselineReplay.path){throw 'Candidate plan or baseline replay binding differs'}
        if($taskPlan.gates.headSamples -ne 6000 -or $taskPlan.gates.normalizedRmseLessThan -ne 0.12 -or $taskPlan.gates.silenceAbsoluteRmseLessThan -ne 0.00001 -or $taskPlan.gates.identifiableLagSamples -ne 0 -or @($taskReplay.cases).Count -ne 2 -or @($taskPlan.baselineEvidence).Count -ne 2){throw 'Candidate must preserve both cases and original gates'}
        foreach($taskCase in $taskConfig.cases){
            $taskProof=@($taskPlan.baselineEvidence | Where-Object {$_.name -eq $taskCase.name})
            $taskBaselineCase=@($taskReplay.cases | Where-Object {$_.name -eq $taskCase.name})
            if($taskProof.Count -ne 1 -or $taskBaselineCase.Count -ne 1 -or $taskBaselineCase[0].status -ne 'collected' -or $taskProof[0].head6000IndependentEqualsProduct -ne $true -or $taskProof[0].head6000ProductEqualsOriginalFailedOutput -ne $true){throw 'Exact baseline onset reproduction was not reviewed'}
            $taskFiles+=Assert-AacFile $taskProof[0].case
            $taskReviewed=[IO.File]::ReadAllText($taskProof[0].case.path) | ConvertFrom-Json
            if($taskReviewed.name -ne $taskCase.name -or $taskReviewed.dispatchJobId -ne $taskReplay.dispatchJobId -or $taskReviewed.reusedCapture.sha256 -ne $taskCase.captureCase.sha256 -or $taskReviewed.tap.pcm.sha256 -ne $taskBaselineCase[0].tap.pcm.sha256){throw 'Candidate input differs from the reviewed baseline'}
            foreach($taskArtifact in @($taskReviewed.independentAac,$taskReviewed.independentDecoded,$taskReviewed.actualDecoded)){$taskFiles+=Assert-AacFile $taskArtifact}
        }
        if($taskConfig.candidateBitrate -eq 320000){
            $taskFiles+=Assert-AacFile $taskConfig.previousCandidateAudit
            $taskPrior=[IO.File]::ReadAllText($taskConfig.previousCandidateAudit.path) | ConvertFrom-Json
            if($taskPrior.candidateBitrate -ne 256000 -or $taskPrior.headsPassed -ne $false -or $taskPrior.candidatePlan.sha256 -ne $taskConfig.candidatePlan.sha256 -or @($taskPrior.cases | Where-Object {$_.headPassed -eq $false}).Count -lt 1){throw '320k requires the bound256k first-window failure audit'}
            $taskFiles+=Assert-AacFile $taskPrior.summary
            $taskPriorSummary=[IO.File]::ReadAllText($taskPrior.summary.path) | ConvertFrom-Json
            if($taskPriorSummary.mode -ne 'Candidate' -or $taskPriorSummary.independentAudioBitrate -ne 256000 -or $taskPriorSummary.dispatchJobId -ne $taskPrior.dispatchJobId -or @($taskPriorSummary.cases).Count -ne 2 -or @($taskPrior.cases).Count -ne 2){throw '256k prior collection is incomplete'}
            $taskNumericFailure=$false
            foreach($taskName in @('mixed31','fullHead')){
                $taskAuditCase=@($taskPrior.cases | Where-Object {$_.name -eq $taskName})
                $taskResultCase=@($taskPriorSummary.cases | Where-Object {$_.name -eq $taskName})
                if($taskAuditCase.Count -ne 1 -or $taskResultCase.Count -ne 1 -or $taskResultCase[0].status -ne 'collected' -or $taskResultCase[0].independentAudioBitrate -ne 256000){throw '256k requires both successful diagnostic collections'}
                $taskFiles+=Assert-AacFile $taskAuditCase[0].candidateCase
                $taskCaseValue=[IO.File]::ReadAllText($taskAuditCase[0].candidateCase.path) | ConvertFrom-Json
                $taskBoundInput=@($taskConfig.cases | Where-Object {$_.name -eq $taskName})[0]
                if($taskCaseValue.name -ne $taskName -or $taskCaseValue.status -ne 'collected' -or $taskCaseValue.dispatchJobId -ne $taskPriorSummary.dispatchJobId -or $taskCaseValue.independentAudioBitrate -ne 256000 -or $taskCaseValue.reusedCapture.sha256 -ne $taskBoundInput.captureCase.sha256 -or $taskCaseValue.independentDecoded.sha256 -ne $taskResultCase[0].independentDecoded.sha256 -or $taskCaseValue.independentDecoded.sha256 -ne $taskAuditCase[0].actualPcm.sha256 -or $taskAuditCase[0].referencePcm.sha256 -ne $taskBoundInput.referencePcm.sha256){throw '256k audit does not bind the two collected cases and original PCM'}
                $taskFiles+=Assert-AacFile $taskAuditCase[0].actualPcm
                $taskErrors=@($taskAuditCase[0].headNormalizedRmse)
                if($taskErrors.Count -ne 2 -or @($taskErrors | Where-Object {$_ -isnot [ValueType] -or [double]::IsNaN([double]$_) -or [double]::IsInfinity([double]$_) -or $_ -lt 0}).Count){throw '256k head errors must be two finite nonnegative values'}
                if(@($taskErrors | Where-Object {$_ -ge 0.12}).Count -gt 0){$taskNumericFailure=$true}
            }
            if(-not $taskNumericFailure){throw '320k requires an actual256k first-window numeric failure'}
        }
        $taskRequestedBitrate=[int]$taskConfig.candidateBitrate;$taskCandidateCount=1
        $taskPurpose='Single-variable AAC bitrate candidate on captured input only; no product or full-engine acceptance claim'
    }elseif($taskConfig.candidateBitrate){throw 'Bitrate candidates require Candidate mode'}
    foreach($taskCase in $taskConfig.cases){
        foreach($taskKey in @('project','referencePcm','actualPcm','baselineDiagnostic')){$taskFiles+=Assert-AacFile $taskCase.$taskKey}
        $taskBaseline=[IO.File]::ReadAllText($taskCase.baselineDiagnostic.path) | ConvertFrom-Json
        $taskExpectedEnd=if($taskCase.name -eq 'mixed31'){930}else{30358}
        if(@($taskBaseline.range).Count -ne 2 -or $taskBaseline.range[0] -ne 0 -or $taskBaseline.range[1] -ne $taskExpectedEnd -or $taskBaseline.settings.audioBitrate -ne 192000 -or $taskBaseline.settings.sampleRate -ne 48000 -or $taskBaseline.settings.channels -ne 2){throw 'Baseline diagnostic does not match the expected failure case'}
        $taskMinimum=if($taskCase.name -eq 'mixed31'){11904000}else{768000}
        foreach($taskKey in @('referencePcm','actualPcm')){if((Get-Item -LiteralPath $taskCase.$taskKey.path).Length -lt $taskMinimum){throw 'Bound PCM does not cover the fixed diagnostic range'}}
        $taskSources+=@($taskBaseline.sources)
        if($taskCase.captureCase){
            $taskCaptured=Read-AacCaptureCase $taskCase
            foreach($taskFile in @($taskCase.captureCase,$taskCaptured.output,$taskCaptured.diagnostic,$taskCaptured.tap.pcm,$taskCaptured.tap.metadata)){$taskFiles+=Assert-AacFile $taskFile}
        }
    }
    $taskPlugin="$MltPrefix\lib\mlt\mltavformat.dll"
    if((Get-FileHash -LiteralPath $taskPlugin -Algorithm SHA256).Hash -ne $taskConfig.pluginSha256){throw 'Expected the explicit diagnostic plugin snapshot; production plugin is not silently replaced'}
    foreach($taskPath in @($taskConfigPath,$PSCommandPath,"$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$PSScriptRoot\Invoke-IsolatedTests.ps1","$PSScriptRoot\Run-IsolatedTestJob.ps1","$taskBuildDir\export-benchmark.exe","$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe","$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe",$taskPlugin,"$MltPrefix\bin\mlt-7.dll","$MltPrefix\bin\mlt++-7.dll")){$taskFiles+=Get-AacFile $taskPath}
    $taskSnapshot=[pscustomobject]@{schemaVersion=1;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSessionContext.Id;files=$taskFiles;sources=$taskSources}
    Assert-AacSnapshot
    New-Item -ItemType Directory -Path $taskExperiment | Out-Null
    Save-AacJson "$taskExperiment\configuration.json" $taskConfig
    Save-AacJson "$taskExperiment\snapshot.json" $taskSnapshot
    Save-AacJson "$taskExperiment\plan.json" ([pscustomobject]@{purpose=$taskPurpose;independentAudioBitrate=$taskRequestedBitrate;cases=@('mixed31:0..930,tap1488896','fullHead:0..60,tap96000');reuseCapturedInput=($taskCaptureCount -eq 2);candidateCount=$taskCandidateCount;originalThresholds=@{normalizedRmseLessThan=0.12;silentAbsoluteRmseLessThan=0.00001;identifiableLagSamples=0;headWindowSamples=6000};budgetsSeconds=@{export=330;independentEncode=60;eachDecode=60;probe=15};note='The2-second fullHead export is diagnostic only. EOF and rate-control context differ from the full export; final acceptance still requires one complete full-gap export after short regression passes.'})
    foreach($taskCaseName in @('mixed31','fullHead')){
        if($taskCleanupUnsafe){throw 'Unsafe child cleanup prevents the next case'}
        Invoke-AacCase (@($taskConfig.cases | Where-Object {$_.name -eq $taskCaseName})[0])
    }
    Assert-AacSnapshot
    if(@($taskCases | Where-Object {$_.status -ne 'collected'}).Count){throw 'AAC diagnostic collection failed; see all retained cases and process results'}
    Write-Host "AAC diagnostic evidence collected: $taskExperiment. Raw acceptance gates were not evaluated or overridden."
} finally {
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    $env:FRAMERAI_AAC_TAP_DIRECTORY=$taskSavedTapDirectory;$env:FRAMERAI_AAC_TAP_SAMPLES=$taskSavedTapSamples
}
