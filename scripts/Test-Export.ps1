param(
    [ValidateSet('Choices','Regression','Short','FullDirect','FullGap','Analysis','ThreadsPrepare','ThreadsInspect','ThreadsShort','ThreadsFullDirect','ThreadsFullGap')][string]$Mode='Regression',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/export-baseline-config.json',
    [string]$OutputDirectory=('.deps/logs/export-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
)
$ErrorActionPreference='Stop'
# This script drives real windows and must never fall back to the working desktop.
. "$PSScriptRoot\Test-Session.ps1"
$taskSessionContext=Assert-IsolatedTestSession
$taskSession=$taskSessionContext.Id
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskLogDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$OutputDirectory))
New-Item -ItemType Directory -Path $taskLogDir -Force | Out-Null
Add-Type -TypeDefinition '
using System;
using System.Runtime.InteropServices;
public static class ExportSystemLoad {
    [DllImport("kernel32.dll")] static extern bool GetSystemTimes(out long idle,out long kernel,out long user);
    public static long[] Read() { long i,k,u; if(!GetSystemTimes(out i,out k,out u)) throw new Exception("GetSystemTimes failed"); return new long[]{i,k+u}; }
}'
$taskResults=@()
$taskSavedAudio=$env:SDL_AUDIODRIVER
$taskSavedScale=$env:QT_SCALE_FACTOR
function Invoke-ExportProcess([string]$Name,[string]$Exe,[string[]]$Arguments,[int]$Seconds,[switch]$Measure) {
    [void](Assert-IsolatedTestSession)
    $taskDirectory=Join-Path $taskLogDir $Name
    New-Item -ItemType Directory -Path $taskDirectory | Out-Null
    if(-not (Test-Path -LiteralPath $Exe)){throw "Missing executable: $Exe"}
    $taskArguments=@($Arguments | ForEach-Object {
        if($_.Contains('"') -or $_.EndsWith('\')){throw 'Unsupported quote or trailing slash in test argument'}
        '"'+$_+'"'
    })
    $taskHash=(Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash
    $taskWatch=[Diagnostics.Stopwatch]::StartNew()
    $taskProcess=$null;$taskCode=1;$taskFailure=$null;$taskCleanupError=$null;$taskTimedOut=$false
    try {
        $taskProcess=Start-Process -FilePath $Exe -ArgumentList $taskArguments -WorkingDirectory $ProjectRoot -NoNewWindow -PassThru -RedirectStandardOutput "$taskDirectory\stdout.txt" -RedirectStandardError "$taskDirectory\stderr.txt"
        [void]$taskProcess.Handle
        $taskSamples=@()
        if($Measure){$taskGpu=Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue;$taskPrevious=[ExportSystemLoad]::Read()}
        while(-not $taskProcess.WaitForExit(5000)){
            if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskTimedOut=$true;break}
            if($Measure){
                $taskCurrent=[ExportSystemLoad]::Read()
                $taskDelta=$taskCurrent[1]-$taskPrevious[1]
                $taskCpu=if($taskDelta -gt 0){100*(1-($taskCurrent[0]-$taskPrevious[0])/[double]$taskDelta)}else{$null}
                $taskPrevious=$taskCurrent
                $taskAffinity=$null
                try {$taskAffinity=$taskProcess.ProcessorAffinity.ToInt64().ToString('x')}catch{}
                $taskGpuStatus='unavailable'
                if($taskGpu){
                    $taskGpuProcess=$null
                    try {
                        $taskGpuProcess=Start-Process -FilePath $taskGpu.Source -ArgumentList @('--query-gpu=timestamp,name,driver_version,utilization.gpu,utilization.memory,memory.used,power.draw','--format=csv,noheader,nounits') -WindowStyle Hidden -PassThru -RedirectStandardOutput "$taskDirectory\gpu-latest.txt" -RedirectStandardError "$taskDirectory\gpu-error.txt"
                        [void]$taskGpuProcess.Handle
                        if(-not $taskGpuProcess.WaitForExit(5000)){$taskGpuStatus='timeout'}
                        elseif($taskGpuProcess.ExitCode -eq 0){
                            Get-Content -LiteralPath "$taskDirectory\gpu-latest.txt" | Add-Content -LiteralPath "$taskDirectory\gpu.csv" -Encoding UTF8
                            $taskGpuStatus='sampled'
                        }else{$taskGpuStatus="exit-$($taskGpuProcess.ExitCode)"}
                    } finally {
                        if($taskGpuProcess){
                            try {
                                if(-not $taskGpuProcess.HasExited){$taskGpuProcess.Kill();if(-not $taskGpuProcess.WaitForExit(5000)){throw 'Unable to stop GPU sampler'}}
                            } finally {$taskGpuProcess.Dispose()}
                        }
                    }
                }
                $taskSamples += [pscustomobject]@{seconds=$taskWatch.Elapsed.TotalSeconds;systemCpuPercent=$taskCpu;runnerAffinityHex=$taskAffinity;gpuStatus=$taskGpuStatus}
                $taskSamples | ConvertTo-Json | Set-Content -LiteralPath "$taskDirectory\load.json" -Encoding UTF8
            }
        }
        if(-not $taskTimedOut){
            $taskCode=$taskProcess.ExitCode
            if($null -eq $taskCode){throw "Missing exit code for $Name"}
        }
    } catch {$taskFailure=$_.Exception.Message}
    finally {
        if($taskProcess){
            try {
                # Also stop on sampling/logging exceptions: no detached export may survive the job.
                if(-not $taskProcess.HasExited){$taskProcess.Kill();if(-not $taskProcess.WaitForExit(10000)){throw "Unable to stop $Name PID $($taskProcess.Id)"}}
            } catch {$taskCleanupError=$_.Exception.Message}
            finally {$taskProcess.Dispose()}
        }
        $taskWatch.Stop()
        if($taskTimedOut){$taskCode=124}
        elseif($taskFailure -or $taskCleanupError){$taskCode=1}
        $taskRecord=[pscustomobject]@{name=$Name;arguments=$Arguments;exitCode=$taskCode;timedOut=$taskTimedOut;error=$taskFailure;cleanupError=$taskCleanupError;seconds=$taskWatch.Elapsed.TotalSeconds;user=$env:USERNAME;session=$taskSession;binarySha256=$taskHash;logs=$taskDirectory}
        $script:taskResults+=$taskRecord
        $taskRecord | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$taskDirectory\result.json" -Encoding UTF8
    }
    Write-Host "$Name : exit $taskCode; logs: $taskDirectory"
    if($taskCode -ne 0){throw "Failed $Name; $taskFailure $taskCleanupError logs: $taskDirectory"}
}

# Thread experiments reuse the same bounded process runner and RDP guard as the baseline.
function Get-ThreadSnapshot {
    $taskSource=Get-Item -LiteralPath $taskConfig.source
    $taskFiles=@()
    foreach($taskPath in @("$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe","$PSScriptRoot\Test-Export.ps1","$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$taskBaseline\manifest.json","$taskBaseline\motion-short.json","$taskBaseline\gap-short.json","$taskBaseline\full-direct.json","$taskBaseline\full-gap.json")){
        $taskFiles += [pscustomobject]@{path=[IO.Path]::GetFullPath($taskPath);sha256=(Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash}
    }
    [pscustomobject]@{schemaVersion=1;source=[pscustomobject]@{path=$taskSource.FullName;bytes=$taskSource.Length;modifiedUtc=$taskSource.LastWriteTimeUtc.ToString('o')};files=$taskFiles}
}
function Assert-ThreadSnapshot {
    $taskSaved=Get-Content -LiteralPath "$taskBaseline\snapshot.json" -Raw | ConvertFrom-Json | ConvertTo-Json -Depth 10 -Compress
    $taskCurrent=Get-ThreadSnapshot | ConvertTo-Json -Depth 10 -Compress
    if($taskCurrent -cne $taskSaved){throw 'Experiment binary/script/project/source snapshot changed. Use a new experiment directory; prior short quality results cannot qualify a different snapshot.'}
}
function Get-ThreadStatistics([object[]]$Values) {
    $taskSorted=@($Values | ForEach-Object {[double]$_} | Sort-Object)
    if($taskSorted.Count -eq 0){return $null}
    $taskMiddle=[int][Math]::Floor($taskSorted.Count/2)
    $taskMedian=if($taskSorted.Count%2){$taskSorted[$taskMiddle]}else{($taskSorted[$taskMiddle-1]+$taskSorted[$taskMiddle])/2}
    [pscustomobject]@{count=$taskSorted.Count;median=$taskMedian;minimum=$taskSorted[0];maximum=$taskSorted[-1];spread=($taskSorted[-1]-$taskSorted[0])}
}
function Save-ThreadSummary {
    $taskGroups=@()
    foreach($taskScenario in @('motion-short','gap-short','full-direct','full-gap')){
        foreach($taskThreads in @(2,4,8)){
            $taskMeasured=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.threads -eq $taskThreads -and $_.role -eq 'measured'})
            if($taskMeasured.Count -eq 0){continue}
            $taskSuccessful=@($taskMeasured | Where-Object {$_.status -eq 'success'})
            $taskGroups += [pscustomobject]@{scenario=$taskScenario;threads=$taskThreads;attempts=$taskMeasured.Count;successful=$taskSuccessful.Count;
                encodeMs=(Get-ThreadStatistics @($taskSuccessful | ForEach-Object {$_.encodeMs}));
                totalMs=(Get-ThreadStatistics @($taskSuccessful | ForEach-Object {$_.totalMs}));
                outputBytes=(Get-ThreadStatistics @($taskSuccessful | ForEach-Object {$_.outputBytes}));
                taskIds=@($taskMeasured | ForEach-Object {$_.taskId})}
        }
    }
    [pscustomobject]@{schemaVersion=1;experiment='h264-video-threads';user=$env:USERNAME;session=$taskSession;manifest="$taskBaseline\manifest.json";snapshot="$taskBaseline\snapshot.json";motionEvidence=$taskConfig.motionEvidence;
        ordering='For each short scenario, one complete warmup per thread followed by rotated rounds 2/4/8, 4/8/2, 8/2/4. Full direct and gap reverse pair order; further full rounds alternate order.';
        cacheCondition='Uncontrolled OS cache; no flush, affinity or CPU Sets changes. Each run follows completion of the previous run and its quality check; no artificial cooldown.';
        qualityDefinition='Every measured short output is compared to the project reference. Full outputs use the unchanged complete frame-count and decode validation. Warmups are retained but excluded from timing statistics.';
        scopeOfLoad='Five-second system CPU samples include all processes and the whole export, not only encoding. GPU query samples are retained separately. Worker affinity and CPU Sets are in each task diagnostic.';
        selection='No automatic candidate or default changes. Full comparison requires an explicitly reviewed short result and candidateThreads configuration.';
        groups=$taskGroups;trials=@($script:taskTrials)} | ConvertTo-Json -Depth 40 | Set-Content -LiteralPath "$taskBaseline\thread-summary.json" -Encoding UTF8
}
function Invoke-ThreadTrial([string]$Name,[string]$Scenario,[int]$Threads,[string]$Role,[int]$Round,[int]$Frames,[switch]$Full) {
    Assert-ThreadSnapshot
    $taskMedia="$taskBaseline\$Name.mkv"
    $taskResult="$taskBaseline\$Name-result.json"
    $taskComparison="$taskBaseline\$Name-comparison.json"
    if((Test-Path -LiteralPath $taskMedia) -or (Test-Path -LiteralPath $taskResult) -or @($script:taskTrials | Where-Object {$_.name -eq $Name}).Count){
        throw "Trial already exists; use a new experiment directory or another fullRound: $Name"
    }
    $taskProject="$taskBaseline\$Scenario.json"
    $taskTrial=[ordered]@{name=$Name;scenario=$Scenario;threads=$Threads;role=$Role;round=$Round;status='running';
        project=$taskProject;projectSha256=(Get-FileHash -LiteralPath $taskProject -Algorithm SHA256).Hash;
        output=$taskMedia;runnerResult=$taskResult;logs=(Join-Path $taskLogDir $Name);taskId=$null;error=$null}
    try {
        $taskBudget=if($Full){7000}else{300}
        Invoke-ExportProcess $Name "$taskBuildDir\export-benchmark.exe" @('run',$taskProject,$taskMedia,$taskResult,"$taskBudget",'--encoder-threads',"$Threads") ($taskBudget+30) -Measure
        $taskRunner=Get-Content -LiteralPath $taskResult -Raw | ConvertFrom-Json
        $taskDiagnostic=Get-Content -LiteralPath $taskRunner.diagnostic -Raw | ConvertFrom-Json
        if($taskDiagnostic.status -ne 'success' -or $taskDiagnostic.settings.requestedH264Threads -ne $Threads -or $taskDiagnostic.settings.videoEncoderThreads -ne $Threads){
            throw 'Successful task and requested thread configuration were not confirmed by the diagnostic'
        }
        if($taskDiagnostic.settings.consumerThreads -ne 2 -or $taskDiagnostic.settings.decoderThreads -ne 2 -or $taskDiagnostic.settings.real_time -ne -2){
            throw 'An unrelated thread/scheduling setting changed'
        }
        if($taskDiagnostic.workerConfiguration.videoEncoderThreads -ne $Threads -or $taskDiagnostic.workerConfiguration.consumerThreads -ne 2 -or $taskDiagnostic.workerConfiguration.decoderThreads -ne 2 -or $taskDiagnostic.workerConfiguration.real_time -ne -2 -or $taskDiagnostic.encoderEvidence.available -ne $true -or $taskDiagnostic.encoderEvidence.threads -ne $Threads){
            throw 'Requested threads were not confirmed by the worker configuration and actual x264 SEI'
        }
        $taskEncoding=@($taskDiagnostic.phases | Where-Object {$_.name -eq 'encode'})
        if($taskEncoding.Count -ne 1 -or $taskEncoding[0].elapsedMs -le 0 -or $taskDiagnostic.totalMs -ne $taskDiagnostic.phaseSumMs -or $taskDiagnostic.outputBytes -le 0){
            throw 'Incomplete stage timing or output metadata'
        }
        $taskTrial.diagnostic=$taskRunner.diagnostic;$taskTrial.taskId=$taskDiagnostic.taskId
        $taskTrial.encodeMs=$taskEncoding[0].elapsedMs
        $taskTrial.totalMs=$taskDiagnostic.totalMs;$taskTrial.outputBytes=$taskDiagnostic.outputBytes
        $taskTrial.workerConfiguration=$taskDiagnostic.workerConfiguration;$taskTrial.encoderEvidence=$taskDiagnostic.encoderEvidence
        $taskTrial.workerStartContext=$taskDiagnostic.workerStartContext;$taskTrial.workerFirstFrameContext=$taskDiagnostic.workerFirstFrameContext;$taskTrial.workerEncodedContext=$taskDiagnostic.workerEncodedContext
        if(-not $Full -and $Role -eq 'measured'){
            Invoke-ExportProcess "$Name-compare" "$taskBuildDir\verify-export.exe" @($taskProject,$taskMedia,'0',"$Frames",$taskComparison) 180
            $taskTrial.comparison=$taskComparison;$taskTrial.quality=Get-Content -LiteralPath $taskComparison -Raw | ConvertFrom-Json
        }
        $taskTrial.status='success'
    } catch {
        $taskTrial.status='failed';$taskTrial.error=$_.Exception.Message
        # Failed exports still have their own task ID and terminating phase.
        try {
            $taskDiagnosticPath=$null
            if(Test-Path -LiteralPath $taskResult){
                $taskRunner=Get-Content -LiteralPath $taskResult -Raw | ConvertFrom-Json
                $taskDiagnosticPath=$taskRunner.diagnostic
            } elseif(Test-Path -LiteralPath (Join-Path $taskTrial.logs 'stdout.txt')){
                $taskDiagnosticLine=Get-Content -LiteralPath (Join-Path $taskTrial.logs 'stdout.txt') | Where-Object {$_ -like 'diagnostic=*'} | Select-Object -Last 1
                if($taskDiagnosticLine){$taskDiagnosticPath=$taskDiagnosticLine.Substring(11)}
            }
            if($taskDiagnosticPath){
                $taskTrial.diagnostic=$taskDiagnosticPath
                $taskFailed=Get-Content -LiteralPath $taskDiagnosticPath -Raw | ConvertFrom-Json
                $taskTrial.taskId=$taskFailed.taskId
            }
        } catch {$taskTrial.diagnosticReadError=$_.Exception.Message}
        throw
    } finally {
        $taskLoadPath=Join-Path $taskTrial.logs 'load.json'
        if(Test-Path -LiteralPath $taskLoadPath){
            try {
                $taskLoads=@(Get-Content -LiteralPath $taskLoadPath -Raw | ConvertFrom-Json)
                $taskCpuSamples=@($taskLoads | Where-Object {$null -ne $_.systemCpuPercent} | ForEach-Object {$_.systemCpuPercent})
                $taskTrial.systemCpuPercent=Get-ThreadStatistics $taskCpuSamples
                $taskTrial.load=$taskLoadPath;$taskTrial.gpuSamples=Join-Path $taskTrial.logs 'gpu.csv'
            } catch {$taskTrial.loadReadError=$_.Exception.Message}
        }
        $script:taskTrials += [pscustomobject]$taskTrial
        Save-ThreadSummary
    }
}
function Invoke-ThreadExperiment {
    $taskMotionStart=if($null -ne $taskConfig.motionStartFrame){[int]$taskConfig.motionStartFrame}else{9000}
    $taskShortFrames=if($null -ne $taskConfig.shortFrames){[int]$taskConfig.shortFrames}else{900}
    $taskRepeats=if($null -ne $taskConfig.repeats){[int]$taskConfig.repeats}else{3}
    if($taskMotionStart -lt 0 -or $taskShortFrames -lt 900 -or $taskShortFrames -gt 1800 -or $taskRepeats -lt 3 -or $taskRepeats -gt 6){throw 'Use nonnegative motionStartFrame, 900..1800 shortFrames and 3..6 repeats'}
    if($Mode -eq 'ThreadsPrepare'){
        Invoke-ExportProcess 'prepare-threads' "$taskBuildDir\export-benchmark.exe" @('prepare-threads',$taskConfig.source,$taskBaseline,"$taskMotionStart","$taskShortFrames") 40
        Get-ThreadSnapshot | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$taskBaseline\snapshot.json" -Encoding UTF8
        Write-Host 'Prepared source windows. Run ThreadsInspect and inspect actual motion/detail before setting motionConfirmed=true and running ThreadsShort.'
        return
    }
    $taskManifest=Get-Content -LiteralPath "$taskBaseline\manifest.json" -Raw | ConvertFrom-Json
    if($taskManifest.experiment -ne 'h264-video-threads' -or $taskManifest.sourceProbe.format.filename -ne $taskConfig.source -or $taskManifest.motionSourceStartFrame -ne $taskMotionStart -or $taskManifest.shortSourceFrames -ne $taskShortFrames){
        throw 'Experiment source/window differs from its prepared manifest'
    }
    Assert-ThreadSnapshot
    if($Mode -eq 'ThreadsInspect'){
        $taskImages=@();$taskImageIndex=0
        foreach($taskOffset in @(0,[int][Math]::Floor($taskShortFrames/3),[int][Math]::Floor(2*$taskShortFrames/3),($taskShortFrames-30))){
            $taskSourceSeconds=($taskMotionStart+$taskOffset)/30.0
            $taskAt=$taskSourceSeconds.ToString('0.000000',[Globalization.CultureInfo]::InvariantCulture)
            $taskImage=Join-Path $taskLogDir ("motion-$taskImageIndex.png")
            Invoke-ExportProcess "inspect-motion-$taskImageIndex" "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-nostdin','-n','-ss',$taskAt,'-i',$taskConfig.source,'-map','0:v:0','-an','-frames:v','1','-vf','scale=960:-2',$taskImage) 30
            $taskImages += [pscustomobject]@{sourceSeconds=$taskSourceSeconds;path=$taskImage}
            ++$taskImageIndex
        }
        [pscustomobject]@{purpose='Source window inspection only; excluded from measured export results. Images must be reviewed before confirming motion/detail.';images=$taskImages} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$taskLogDir\motion-inspection.json" -Encoding UTF8
        return
    }
    if($taskConfig.motionConfirmed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.motionEvidence)){
        throw 'Inspect sampled source images, then set motionConfirmed=true and motionEvidence to the evidence path/description'
    }
    $script:taskTrials=@()
    if(Test-Path -LiteralPath "$taskBaseline\thread-summary.json"){
        $script:taskTrials=@((Get-Content -LiteralPath "$taskBaseline\thread-summary.json" -Raw | ConvertFrom-Json).trials)
    }
    $taskConfig | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$taskLogDir\experiment-config.json" -Encoding UTF8
    Invoke-ExportProcess 'ffmpeg-version' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-version') 15
    if($Mode -eq 'ThreadsShort'){
        $taskScenarios=if($taskConfig.shortScenario){@([string]$taskConfig.shortScenario)}else{@('motion-short','gap-short')}
        foreach($taskScenario in $taskScenarios){
            if($taskScenario -notin @('motion-short','gap-short')){throw 'shortScenario must be motion-short or gap-short; omit to run both'}
            $taskFrames=$taskShortFrames+$(if($taskScenario -eq 'gap-short'){30}else{0})
            foreach($taskThreads in @(2,4,8)){
                Invoke-ThreadTrial "$taskScenario-warmup-t$taskThreads" $taskScenario $taskThreads 'warmup' 0 $taskFrames
            }
            for($taskRound=0;$taskRound -lt $taskRepeats;++$taskRound){
                for($taskOffset=0;$taskOffset -lt 3;++$taskOffset){
                    $taskThreads=@(2,4,8)[($taskRound+$taskOffset)%3]
                    $taskName='{0}-r{1:d2}-t{2}' -f $taskScenario,($taskRound+1),$taskThreads
                    Invoke-ThreadTrial $taskName $taskScenario $taskThreads 'measured' ($taskRound+1) $taskFrames
                }
            }
        }
    } else {
        $taskCandidate=[int]$taskConfig.candidateThreads
        if($taskCandidate -notin @(4,8) -or $taskConfig.shortComparisonsReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.candidateReason)){
            throw 'Full comparison needs explicit candidateThreads=4|8, shortComparisonsReviewed=true and candidateReason; the script does not select or adopt a winner'
        }
        foreach($taskScenario in @('motion-short','gap-short')){
            foreach($taskThreads in @(2,4,8)){
                $taskPassed=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.threads -eq $taskThreads -and $_.role -eq 'measured' -and $_.status -eq 'success' -and $_.quality})
                if($taskPassed.Count -lt 3){throw "Three successful measured quality comparisons required: $taskScenario threads $taskThreads"}
            }
        }
        if(@($script:taskTrials | Where-Object {$_.role -eq 'measured' -and $_.status -ne 'success'}).Count){throw 'A measured trial failed; inspect the retained failure before starting a fresh accepted experiment'}
        $taskRound=if($null -ne $taskConfig.fullRound){[int]$taskConfig.fullRound}else{1}
        if($taskRound -lt 1 -or $taskRound -gt 6){throw 'fullRound must be 1..6'}
        $taskScenario=if($Mode -eq 'ThreadsFullDirect'){'full-direct'}else{'full-gap'}
        $taskWarmupScenario=if($Mode -eq 'ThreadsFullDirect'){'motion-short'}else{'gap-short'}
        $taskWarmupFrames=$taskShortFrames+$(if($Mode -eq 'ThreadsFullGap'){30}else{0})
        $taskOrder=if(($Mode -eq 'ThreadsFullDirect') -eq ($taskRound%2 -eq 1)){@(2,$taskCandidate)}else{@($taskCandidate,2)}
        foreach($taskThreads in $taskOrder){
            $taskName='{0}-r{1:d2}-warmup-t{2}' -f $taskScenario,$taskRound,$taskThreads
            Invoke-ThreadTrial $taskName $taskWarmupScenario $taskThreads 'warmup' $taskRound $taskWarmupFrames
        }
        foreach($taskThreads in $taskOrder){
            $taskName='{0}-r{1:d2}-t{2}' -f $taskScenario,$taskRound,$taskThreads
            Invoke-ThreadTrial $taskName $taskScenario $taskThreads 'measured' $taskRound 0 -Full
        }
    }
    Save-ThreadSummary
}

Push-Location -LiteralPath $ProjectRoot
try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1'
    if($Mode -in @('Regression','Choices')) {
        if($Mode -eq 'Regression') {
        Invoke-ExportProcess 'container-tests' "$taskBuildDir\container-tests.exe" @('-o',"$taskLogDir\container-test.txt,txt") 60
        Invoke-ExportProcess 'export-tests' "$taskBuildDir\export-tests.exe" @('-o',"$taskLogDir\export-test.txt,txt") 180
        Invoke-ExportProcess 'export-ui' "$taskBuildDir\range-editor-tests.exe" @('directRangesAndExport','-o',"$taskLogDir\export-ui.txt,txt") 300
        }
        Invoke-ExportProcess 'export-choice-ui' "$taskBuildDir\editor-tests.exe" @('controlsKeepPicture:synthetic','exportQualityChoices','exportFormatChoices','-o',"$taskLogDir\export-choice-ui.txt,txt") 120
    } else {
        $taskConfig=Get-Content -LiteralPath ([IO.Path]::Combine($ProjectRoot,$Configuration)) -Raw | ConvertFrom-Json
        $taskBaseline=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$taskConfig.directory))
        if($Mode -like 'Threads*'){
            Invoke-ThreadExperiment
            return
        }
        if($Mode -eq 'Analysis'){
            Invoke-ExportProcess 'ffmpeg-version' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-version') 15
            foreach($taskPacketName in @('source','short-direct','short-gap','full-direct','full-gap')){
                $taskMedia=if($taskPacketName -eq 'source'){$taskConfig.source}else{"$taskBaseline\$taskPacketName.mkv"}
                Invoke-ExportProcess ("packets-"+$taskPacketName) "$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe" @('-v','error','-show_packets','-show_entries','packet=stream_index,size','-of','json',$taskMedia) 90
            }
        }
        if($Mode -eq 'Short'){
            if(-not (Test-Path -LiteralPath "$taskBaseline\manifest.json")){
                Invoke-ExportProcess 'prepare' "$taskBuildDir\export-benchmark.exe" @('prepare',$taskConfig.source,$taskBaseline) 40
            } else {
                $taskManifest=Get-Content -LiteralPath "$taskBaseline\manifest.json" -Raw | ConvertFrom-Json
                if($taskManifest.sourceProbe.format.filename -ne $taskConfig.source){throw 'Existing baseline belongs to another source'}
            }
            if($taskConfig.historicalOutput){Invoke-ExportProcess 'historical-probe' "$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe" @('-v','error','-show_streams','-show_format','-of','json',$taskConfig.historicalOutput) 30}
        }
        $taskNames=switch($Mode){'Short'{@('short-direct','short-gap')};'FullDirect'{@('full-direct')};'FullGap'{@('full-gap')}}
        foreach($taskName in $taskNames){
            $taskBudget=if($Mode -eq 'Short'){300}else{7000}
            Invoke-ExportProcess $taskName "$taskBuildDir\export-benchmark.exe" @('run',"$taskBaseline\$taskName.json","$taskBaseline\$taskName.mkv","$taskBaseline\$taskName-result.json","$taskBudget") ($taskBudget+30) -Measure
            if($Mode -eq 'Short'){
                $taskFrames=if($taskName -eq 'short-direct'){'900'}else{'930'}
                Invoke-ExportProcess "$taskName-compare" "$taskBuildDir\verify-export.exe" @("$taskBaseline\$taskName.json","$taskBaseline\$taskName.mkv",'0',$taskFrames,"$taskBaseline\$taskName-comparison.json") 150
            }
        }
    }
} finally {
    $taskResults | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$taskLogDir\results.json" -Encoding UTF8
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    Pop-Location
}
