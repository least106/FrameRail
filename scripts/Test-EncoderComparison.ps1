param(
    [ValidateSet('Prepare','Inspect','Calibrate','Short','FullDirect','FullGap')][string]$Mode='Prepare',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/encoder-comparison-config.json',
    [string]$OutputDirectory=('.deps/logs/encoder-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskSessionContext=Assert-IsolatedTestSession
$taskSession=$taskSessionContext.Id
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskLogDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$OutputDirectory))
$taskConfig=Get-Content -LiteralPath ([IO.Path]::Combine($ProjectRoot,$Configuration)) -Raw -Encoding UTF8 | ConvertFrom-Json
$taskExperiment=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$taskConfig.directory))
New-Item -ItemType Directory -Path $taskLogDir | Out-Null
$taskSavedAudio=$env:SDL_AUDIODRIVER;$taskSavedScale=$env:QT_SCALE_FACTOR
$taskProcesses=@();$taskTrials=@();$taskGpuEncoderState='unknown'
$taskGpu=Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
$taskCandidateNames=@('p5-cq18','p5-cq20','p6-cq18')
Add-Type -TypeDefinition '
using System;
using System.Runtime.InteropServices;
public static class EncoderComparisonLoad {
    [DllImport("kernel32.dll")] static extern bool GetSystemTimes(out long idle,out long kernel,out long user);
    public static long[] Read() { long i,k,u; if(!GetSystemTimes(out i,out k,out u)) throw new Exception("GetSystemTimes failed"); return new long[]{i,k+u}; }
}'
function Save-ComparisonJson([string]$Path,$Value) {
    $taskTemporary=$Path+'.tmp'
    $Value | ConvertTo-Json -Depth 50 | Set-Content -LiteralPath $taskTemporary -Encoding UTF8
    Move-Item -LiteralPath $taskTemporary -Destination $Path -Force
}
function Get-ComparisonStats([object[]]$Values) {
    $taskSorted=@($Values | ForEach-Object {[double]$_} | Sort-Object)
    if($taskSorted.Count -eq 0){return $null}
    $taskMiddle=[int][Math]::Floor($taskSorted.Count/2)
    $taskMedian=if($taskSorted.Count%2){$taskSorted[$taskMiddle]}else{($taskSorted[$taskMiddle-1]+$taskSorted[$taskMiddle])/2}
    [pscustomobject]@{count=$taskSorted.Count;median=$taskMedian;minimum=$taskSorted[0];maximum=$taskSorted[-1];spread=($taskSorted[-1]-$taskSorted[0])}
}
function Read-ComparisonGpu([string]$Directory) {
    if(-not $taskGpu){return [pscustomobject]@{status='tool-unavailable';encoderStatus='unavailable';rows=@()}}
    $taskWithEncoder=$script:taskGpuEncoderState -ne 'unavailable'
    $taskFields='timestamp,index,name,driver_version,utilization.gpu'
    if($taskWithEncoder){$taskFields+=',utilization.encoder'}
    # File.ReadAllLines/Text return plain strings: Get-Content carries provider metadata that JSON can recursively expand.
    $taskGpuProcess=$null;$taskStatus='unavailable';$taskRows=@();$taskError=$null
    try {
        $taskGpuProcess=Start-Process -FilePath $taskGpu.Source -ArgumentList @("--query-gpu=$taskFields",'--format=csv,noheader,nounits') -WindowStyle Hidden -PassThru -RedirectStandardOutput "$Directory\gpu-latest.csv" -RedirectStandardError "$Directory\gpu-error.txt"
        [void]$taskGpuProcess.Handle
        if(-not $taskGpuProcess.WaitForExit(5000)){$taskStatus='timeout'}
        elseif($taskGpuProcess.ExitCode -eq 0){$taskStatus='sampled';$taskRows=@([IO.File]::ReadAllLines("$Directory\gpu-latest.csv"))}
        else{$taskStatus="exit-$($taskGpuProcess.ExitCode)";$taskError=if([IO.File]::Exists("$Directory\gpu-error.txt")){[IO.File]::ReadAllText("$Directory\gpu-error.txt")}else{$null}}
    } catch {$taskStatus='query-failed';$taskError=$_.Exception.Message}
    finally {
        if($taskGpuProcess){
            try {if(-not $taskGpuProcess.HasExited){$taskGpuProcess.Kill();if(-not $taskGpuProcess.WaitForExit(5000)){throw 'Unable to stop GPU sampler'}}}
            finally {$taskGpuProcess.Dispose()}
        }
    }
    if($taskWithEncoder -and $taskStatus -ne 'sampled'){
        $script:taskGpuEncoderState='unavailable'
        Save-ComparisonJson "$Directory\gpu-encoder-unavailable.json" ([pscustomobject]@{query=$taskFields;status=$taskStatus;error=$taskError;note='Encoder utilization was not available from this query; generic GPU utilization is not substituted for it.'})
        return Read-ComparisonGpu $Directory
    }
    if($taskWithEncoder -and $taskStatus -eq 'sampled'){$script:taskGpuEncoderState='available'}
    $taskEncoderStatus=$script:taskGpuEncoderState
    if($taskWithEncoder -and $taskStatus -eq 'sampled'){
        $taskNumericEncoderRows=@($taskRows | Where-Object {($_ -split ',')[-1].Trim() -match '^\d+(\.\d+)?$'})
        if($taskNumericEncoderRows.Count -eq 0){$taskEncoderStatus='value-unavailable'}
        elseif($taskNumericEncoderRows.Count -lt $taskRows.Count){$taskEncoderStatus='partially-available'}
    }
    # Field support and sample availability differ; N/A values are never coerced to zero.
    [pscustomobject]@{status=$taskStatus;encoderQueryStatus=$script:taskGpuEncoderState;encoderStatus=$taskEncoderStatus;fields=$taskFields;rows=$taskRows;error=$taskError;
        scope='All activity on the GPU, including remote desktop and other applications; not proof of this worker using NVENC.'}
}
function Invoke-ComparisonProcess([string]$Name,[string]$Exe,[string[]]$Arguments,[int]$Seconds,[switch]$Measure) {
    [void](Assert-IsolatedTestSession)
    $taskDirectory=Join-Path $taskLogDir $Name
    New-Item -ItemType Directory -Path $taskDirectory | Out-Null
    $taskHash=(Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash
    $taskArguments=@($Arguments | ForEach-Object {
        if($_.Contains('"') -or $_.EndsWith('\')){throw 'Unsupported quote or trailing slash in test argument'}
        '"'+$_+'"'
    })
    $taskWatch=[Diagnostics.Stopwatch]::StartNew();$taskProcess=$null;$taskCode=1;$taskFailure=$null;$taskCleanupError=$null;$taskTimedOut=$false;$taskSamples=@()
    try {
        $taskProcess=Start-Process -FilePath $Exe -ArgumentList $taskArguments -WorkingDirectory $ProjectRoot -NoNewWindow -PassThru -RedirectStandardOutput "$taskDirectory\stdout.txt" -RedirectStandardError "$taskDirectory\stderr.txt"
        [void]$taskProcess.Handle
        if($Measure){$taskPrevious=[EncoderComparisonLoad]::Read()}
        while(-not $taskProcess.WaitForExit(5000)){
            if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskTimedOut=$true;break}
            if($Measure){
                $taskCurrent=[EncoderComparisonLoad]::Read();$taskDelta=$taskCurrent[1]-$taskPrevious[1]
                $taskCpu=if($taskDelta -gt 0){100*(1-($taskCurrent[0]-$taskPrevious[0])/[double]$taskDelta)}else{$null}
                $taskPrevious=$taskCurrent;$taskAffinity=$null
                try {$taskAffinity=$taskProcess.ProcessorAffinity.ToInt64().ToString('x')}catch{}
                $taskSamples += [pscustomobject]@{seconds=$taskWatch.Elapsed.TotalSeconds;systemCpuPercent=$taskCpu;runnerAffinityHex=$taskAffinity;gpu=(Read-ComparisonGpu $taskDirectory)}
                Save-ComparisonJson "$taskDirectory\load.json" @($taskSamples)
            }
        }
        if(-not $taskTimedOut){$taskCode=$taskProcess.ExitCode;if($null -eq $taskCode){throw 'Child process returned no exit code'}}
    } catch {$taskFailure=$_.Exception.Message}
    finally {
        if($taskProcess){
            try {if(-not $taskProcess.HasExited){$taskProcess.Kill();if(-not $taskProcess.WaitForExit(10000)){throw "Unable to stop PID $($taskProcess.Id)"}}}
            catch {$taskCleanupError=$_.Exception.Message}
            finally {$taskProcess.Dispose()}
        }
        $taskWatch.Stop()
        if($taskTimedOut){$taskCode=124}elseif($taskFailure -or $taskCleanupError){$taskCode=1}
        $taskRecord=[pscustomobject]@{name=$Name;arguments=$Arguments;exitCode=$taskCode;timedOut=$taskTimedOut;error=$taskFailure;cleanupError=$taskCleanupError;
            seconds=$taskWatch.Elapsed.TotalSeconds;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;binarySha256=$taskHash;logs=$taskDirectory}
        $script:taskProcesses+=$taskRecord
        Save-ComparisonJson "$taskDirectory\result.json" $taskRecord
    }
    Write-Host "$Name : exit $taskCode; logs: $taskDirectory"
    if($taskCode -ne 0){throw "Failed $Name; $taskFailure $taskCleanupError logs: $taskDirectory"}
}
function Get-ComparisonPlan {
    $taskMotion=if($null -ne $taskConfig.motionStartFrame){[int]$taskConfig.motionStartFrame}else{9000}
    $taskFrames=if($null -ne $taskConfig.shortFrames){[int]$taskConfig.shortFrames}else{900}
    $taskRepeats=if($null -ne $taskConfig.repeats){[int]$taskConfig.repeats}else{3}
    if($taskMotion -lt 0 -or $taskFrames -lt 900 -or $taskFrames -gt 1800 -or $taskRepeats -lt 3 -or $taskRepeats -gt 6){throw 'Require nonnegative motionStartFrame, 900..1800 shortFrames and 3..6 repeats'}
    $taskCriteria=[ordered]@{}
    foreach($taskKey in @('maxPsnrDropDb','maxRgbRmseIncreasePercent','maxSizeIncreasePercent','minTotalGainPercent')){
        $taskValue=$taskConfig.criteria.$taskKey
        if($null -eq $taskValue -or $taskValue -is [string] -or $taskValue -is [bool] -or [double]$taskValue -lt 0 -or [double]$taskValue -gt 100){throw "Provide a numeric, predeclared criteria.$taskKey in 0..100"}
        $taskCriteria[$taskKey]=[double]$taskValue
    }
    [pscustomobject]@{schemaVersion=1;experiment='h264-encoders';motionStartFrame=$taskMotion;shortFrames=$taskFrames;repeats=$taskRepeats;
        baseline='libx264 default video threads 8, CRF18 fast';candidates=$taskCandidateNames;criteria=[pscustomobject]$taskCriteria;
        fixed='Decode threads2, shared consumer threads2, real_time=-2, 1080p30 SDR BT709 yuv420p, AAC192k 48kHz stereo, full frame count and decode validation';
        warmup='Calibration is for quality selection and not a repeated speed baseline. After selection, each scenario/encoder receives one complete export warmup. Three or more measured pairs alternate order.';
        cache='Uncontrolled OS cache; no flush, CPU Sets, affinity or Process Lasso changes';
        quality='Short output comparison includes periodic pictures, cut boundaries, audio lag and PCM windows. CRF and CQ numbers are not equivalent. Manual motion/detail review is required; no perceptual equivalence claim.'}
}
function Get-ComparisonSnapshot {
    $taskSource=Get-Item -LiteralPath $taskConfig.source;$taskFiles=@()
    foreach($taskPath in @("$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe","$PSScriptRoot\Test-EncoderComparison.ps1","$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$taskExperiment\manifest.json","$taskExperiment\plan.json","$taskExperiment\motion-short.json","$taskExperiment\gap-short.json","$taskExperiment\full-direct.json","$taskExperiment\full-gap.json")){
        $taskFiles += [pscustomobject]@{path=[IO.Path]::GetFullPath($taskPath);sha256=(Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash}
    }
    [pscustomobject]@{schemaVersion=1;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;
        source=[pscustomobject]@{path=$taskSource.FullName;bytes=$taskSource.Length;modifiedUtc=$taskSource.LastWriteTimeUtc.ToString('o')};files=$taskFiles}
}
function Assert-ComparisonSnapshot {
    $taskSaved=Get-Content -LiteralPath "$taskExperiment\snapshot.json" -Raw -Encoding UTF8 | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    $taskCurrent=Get-ComparisonSnapshot | ConvertTo-Json -Depth 12 -Compress
    if($taskCurrent -cne $taskSaved){throw 'Experiment identity/binary/script/project/source snapshot changed; use a new directory'}
    $taskSavedPlan=Get-Content -LiteralPath "$taskExperiment\plan.json" -Raw -Encoding UTF8 | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    if(($taskPlan | ConvertTo-Json -Depth 12 -Compress) -cne $taskSavedPlan){throw 'Experiment window, repeats or predeclared criteria changed; use a new directory'}
}
function Save-ComparisonSummary {
    $taskGroups=@()
    foreach($taskScenario in @('motion-short','gap-short','full-direct','full-gap')){
        foreach($taskProfile in @('software8')+$taskCandidateNames){
            $taskMeasured=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq $taskProfile -and $_.role -eq 'measured'})
            if($taskMeasured.Count -eq 0){continue}
            $taskPassed=@($taskMeasured | Where-Object {$_.status -eq 'success'})
            $taskGroups += [pscustomobject]@{scenario=$taskScenario;profile=$taskProfile;attempts=$taskMeasured.Count;successful=$taskPassed.Count;
                encodeMs=(Get-ComparisonStats @($taskPassed | ForEach-Object {$_.encodeMs}));totalMs=(Get-ComparisonStats @($taskPassed | ForEach-Object {$_.totalMs}));
                outputBytes=(Get-ComparisonStats @($taskPassed | ForEach-Object {$_.outputBytes}));taskIds=@($taskMeasured | ForEach-Object {$_.taskId})}
        }
    }
    Save-ComparisonJson "$taskExperiment\encoder-summary.json" ([pscustomobject]@{schemaVersion=1;experiment='h264-encoders';plan="$taskExperiment\plan.json";snapshot="$taskExperiment\snapshot.json";
        account=$taskSessionContext.Account;session=$taskSession;groups=$taskGroups;trials=@($script:taskTrials);
        measurement='Diagnostic stage/total times exclude quality comparison. Five-second whole-system CPU/GPU sampling includes other activity. Encoder GPU utilization is not worker-attributed. No samples removed or automatic adoption.'})
}
function Invoke-EncoderTrial([string]$Name,[string]$Scenario,[string]$Profile,[string]$Role,[int]$Round,[switch]$Full,[switch]$Frames) {
    Assert-ComparisonSnapshot
    $taskMedia="$taskExperiment\$Name.mkv";$taskResult="$taskExperiment\$Name-result.json";$taskComparison="$taskExperiment\$Name-comparison.json";$taskProject="$taskExperiment\$Scenario.json"
    if((Test-Path -LiteralPath $taskMedia) -or (Test-Path -LiteralPath $taskResult) -or @($script:taskTrials | Where-Object {$_.name -eq $Name}).Count){throw "Trial already exists: $Name"}
    $taskCodec=if($Profile -eq 'software8'){'libx264'}else{'h264_nvenc'}
    if($Profile -ne 'software8' -and $Profile -notin $taskCandidateNames){throw 'Unknown candidate'}
    $taskBudget=if($Full){7000}else{300}
    $taskArgs=@('run',$taskProject,$taskMedia,$taskResult,"$taskBudget",'--codec',$taskCodec)
    if($Profile -ne 'software8'){$taskPreset=$Profile.Substring(0,2);$taskCq=[int]$Profile.Substring(5);$taskArgs+=@('--nvenc-preset',$taskPreset,'--nvenc-cq',"$taskCq")}
    $taskTrial=[ordered]@{name=$Name;scenario=$Scenario;profile=$Profile;role=$Role;round=$Round;status='running';codec=$taskCodec;project=$taskProject;
        projectSha256=(Get-FileHash -LiteralPath $taskProject -Algorithm SHA256).Hash;output=$taskMedia;runnerResult=$taskResult;logs=(Join-Path $taskLogDir $Name);taskId=$null;error=$null}
    try {
        Invoke-ComparisonProcess $Name "$taskBuildDir\export-benchmark.exe" $taskArgs ($taskBudget+30) -Measure
        $taskRunner=Get-Content -LiteralPath $taskResult -Raw -Encoding UTF8 | ConvertFrom-Json
        $taskDiagnostic=Get-Content -LiteralPath $taskRunner.diagnostic -Raw -Encoding UTF8 | ConvertFrom-Json
        $taskTrial.diagnostic=$taskRunner.diagnostic;$taskTrial.taskId=$taskDiagnostic.taskId
        if($taskDiagnostic.status -ne 'success' -or $taskDiagnostic.settings.vcodec -ne $taskCodec -or $taskDiagnostic.workerConfiguration.vcodec -ne $taskCodec){throw 'Requested codec was not confirmed by the worker diagnostic'}
        if($taskDiagnostic.settings.consumerThreads -ne 2 -or $taskDiagnostic.settings.decoderThreads -ne 2 -or $taskDiagnostic.settings.real_time -ne -2){throw 'An unrelated scheduling setting changed'}
        if($taskCodec -eq 'libx264'){
            if($taskDiagnostic.settings.videoEncoderThreads -ne 8 -or $null -ne $taskDiagnostic.settings.requestedH264Threads -or $taskDiagnostic.encoderEvidence.available -ne $true -or $taskDiagnostic.encoderEvidence.threads -ne 8){throw 'Normal software default8 was not confirmed by configuration and x264 SEI'}
        } else {
            if($taskDiagnostic.settings.preset -ne $taskPreset -or $taskDiagnostic.settings.qualityMode -ne 'cq' -or $taskDiagnostic.settings.quality -ne $taskCq){throw 'NVENC preset/quality diagnostic mismatch'}
            # Match the live h264_nvenc context and its actual AVOptions; generic H.264 output/GPU usage is insufficient.
            $taskEvidence=$taskDiagnostic.encoderEvidence;$taskActual=$taskEvidence.encoderOptionsAtClose
            $taskExpectedFrames=$taskDiagnostic.range[1]-$taskDiagnostic.range[0]
            if($taskEvidence.available -ne $true -or $taskEvidence.codec -ne 'h264_nvenc' -or $taskEvidence.codecOpenAtClose -ne $true -or $taskEvidence.acceptedSendCallsAtClose -lt $taskExpectedFrames -or
                $taskActual.cq -ne $taskCq -or $taskActual.presetName -ne $taskPreset -or $taskActual.rcName -ne 'vbr' -or $taskActual.tuneName -ne 'hq' -or $taskActual.multipassName -ne 'disabled'){
                throw 'Actual initialized NVENC codec/output/configuration evidence did not match the candidate'
            }
            if($taskDiagnostic.workerConfiguration.qualityMode -ne 'cq' -or $taskDiagnostic.workerConfiguration.quality -ne $taskCq -or $taskDiagnostic.workerConfiguration.preset -ne $taskPreset){throw 'NVENC consumer configuration differs from request'}
        }
        $taskEncoding=@($taskDiagnostic.phases | Where-Object {$_.name -eq 'encode'})
        if($taskEncoding.Count -ne 1 -or $taskEncoding[0].elapsedMs -le 0 -or $taskDiagnostic.totalMs -ne $taskDiagnostic.phaseSumMs -or $taskDiagnostic.outputBytes -le 0){throw 'Incomplete stage/output metadata'}
        $taskTrial.encodeMs=$taskEncoding[0].elapsedMs;$taskTrial.totalMs=$taskDiagnostic.totalMs;$taskTrial.phases=$taskDiagnostic.phases;$taskTrial.outputBytes=$taskDiagnostic.outputBytes
        $taskTrial.settings=$taskDiagnostic.settings;$taskTrial.workerConfiguration=$taskDiagnostic.workerConfiguration;$taskTrial.encoderEvidence=$taskDiagnostic.encoderEvidence
        $taskTrial.workerStartContext=$taskDiagnostic.workerStartContext;$taskTrial.workerFirstFrameContext=$taskDiagnostic.workerFirstFrameContext;$taskTrial.workerEncodedContext=$taskDiagnostic.workerEncodedContext
        if(-not $Full -and $Role -ne 'warmup'){
            $taskFrameCount=$taskPlan.shortFrames+$(if($Scenario -eq 'gap-short'){30}else{0})
            $taskCompareArgs=@($taskProject,$taskMedia,'0',"$taskFrameCount",$taskComparison)
            if($Frames){$taskTrial.framesDirectory="$taskExperiment\$Name-frames";$taskCompareArgs+=@('--frames-dir',$taskTrial.framesDirectory)}
            Invoke-ComparisonProcess "$Name-compare" "$taskBuildDir\verify-export.exe" $taskCompareArgs 180
            $taskTrial.comparison=$taskComparison;$taskTrial.quality=Get-Content -LiteralPath $taskComparison -Raw -Encoding UTF8 | ConvertFrom-Json
        }
        $taskTrial.status='success'
    } catch {
        $taskTrial.status='failed';$taskTrial.error=$_.Exception.Message
        try {
            $taskDiagnosticPath=$null
            if(Test-Path -LiteralPath $taskResult){$taskDiagnosticPath=(Get-Content -LiteralPath $taskResult -Raw -Encoding UTF8 | ConvertFrom-Json).diagnostic}
            elseif(Test-Path -LiteralPath (Join-Path $taskTrial.logs 'stdout.txt')){
                $taskLine=Get-Content -LiteralPath (Join-Path $taskTrial.logs 'stdout.txt') | Where-Object {$_ -like 'diagnostic=*'} | Select-Object -Last 1
                if($taskLine){$taskDiagnosticPath=$taskLine.Substring(11)}
            }
            if($taskDiagnosticPath){$taskTrial.diagnostic=$taskDiagnosticPath;$taskTrial.taskId=(Get-Content -LiteralPath $taskDiagnosticPath -Raw -Encoding UTF8 | ConvertFrom-Json).taskId}
        } catch {$taskTrial.diagnosticReadError=$_.Exception.Message}
        throw
    } finally {
        $taskTrial.load=Join-Path $taskTrial.logs 'load.json'
        if(Test-Path -LiteralPath $taskTrial.load){
            try {$taskLoads=@(Get-Content -LiteralPath $taskTrial.load -Raw -Encoding UTF8 | ConvertFrom-Json);$taskTrial.systemCpuPercent=Get-ComparisonStats @($taskLoads | Where-Object {$null -ne $_.systemCpuPercent} | ForEach-Object {$_.systemCpuPercent})}
            catch {$taskTrial.loadReadError=$_.Exception.Message}
        }
        $script:taskTrials += [pscustomobject]$taskTrial
        Save-ComparisonSummary
    }
}
function Get-QualityGate($Baseline,$Candidate) {
    if(-not $Baseline.quality -or -not $Candidate.quality -or $Baseline.status -ne 'success' -or $Candidate.status -ne 'success'){throw 'Successful reference quality reports are required'}
    $taskPsnrDrop=if($null -eq $Baseline.quality.sampledRgbPsnrDb){if($null -eq $Candidate.quality.sampledRgbPsnrDb){0}else{[double]::PositiveInfinity}}else{if($null -eq $Candidate.quality.sampledRgbPsnrDb){[double]::NegativeInfinity}else{$Baseline.quality.sampledRgbPsnrDb-$Candidate.quality.sampledRgbPsnrDb}}
    $taskRmseIncrease=if($Baseline.quality.sampledRgbRmse -eq 0){if($Candidate.quality.sampledRgbRmse -eq 0){0}else{[double]::PositiveInfinity}}else{100*($Candidate.quality.sampledRgbRmse/$Baseline.quality.sampledRgbRmse-1)}
    $taskSizeIncrease=100*($Candidate.outputBytes/$Baseline.outputBytes-1)
    $taskLagMatches=$Candidate.quality.audioLagSamples -eq $Baseline.quality.audioLagSamples
    [pscustomobject]@{baselineTaskId=$Baseline.taskId;candidateTaskId=$Candidate.taskId;psnrDropDb=$taskPsnrDrop;rgbRmseIncreasePercent=$taskRmseIncrease;sizeIncreasePercent=$taskSizeIncrease;audioLagMatches=$taskLagMatches;
        passed=($taskPsnrDrop -le $taskPlan.criteria.maxPsnrDropDb -and $taskRmseIncrease -le $taskPlan.criteria.maxRgbRmseIncreasePercent -and $taskSizeIncrease -le $taskPlan.criteria.maxSizeIncreasePercent -and $taskLagMatches)}
}
function Assert-SelectedCandidate {
    if($taskConfig.selectedCandidate -notin $taskCandidateNames -or $taskConfig.calibrationReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.selectionReason) -or [string]::IsNullOrWhiteSpace($taskConfig.visualReviewEvidence)){throw 'Select a calibrated candidate explicitly and provide calibrationReviewed, selectionReason and visualReviewEvidence'}
    $taskGates=@()
    foreach($taskScenario in @('motion-short','gap-short')){
        foreach($taskProfile in @('software8')+$taskCandidateNames){
            if(@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq $taskProfile -and $_.role -eq 'calibration' -and $_.status -eq 'success' -and $_.quality}).Count -ne 1){throw 'All declared calibration outputs must be retained and checked before selection'}
        }
        $taskBase=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq 'software8' -and $_.role -eq 'calibration'})[0]
        $taskChoice=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq $taskConfig.selectedCandidate -and $_.role -eq 'calibration'})[0]
        $taskGate=Get-QualityGate $taskBase $taskChoice;$taskGates+=$taskGate
        if(-not $taskGate.passed){Save-ComparisonJson "$taskLogDir\selection-rejected.json" $taskGates;throw 'Selected candidate fails the predeclared calibration quality/size/audio gate'}
    }
    $taskSelection=[pscustomobject]@{candidate=$taskConfig.selectedCandidate;reason=$taskConfig.selectionReason;visualReviewEvidence=$taskConfig.visualReviewEvidence;calibrationGates=$taskGates}
    if(Test-Path -LiteralPath "$taskExperiment\selection.json"){
        $taskSaved=Get-Content -LiteralPath "$taskExperiment\selection.json" -Raw -Encoding UTF8 | ConvertFrom-Json
        if($taskSaved.candidate -ne $taskSelection.candidate){throw 'Candidate is already locked; use a fresh experiment for another candidate'}
    }else{Save-ComparisonJson "$taskExperiment\selection.json" $taskSelection}
}
function Assert-FullComparisonGate {
    if($taskConfig.shortComparisonsReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.fullComparisonReason)){throw 'Full comparison needs an explicit review and fullComparisonReason'}
    if(@($script:taskTrials | Where-Object {$_.status -ne 'success'}).Count){throw 'Experiment contains a failed trial; review failure and use a new accepted experiment'}
    $taskGates=@()
    foreach($taskScenario in @('motion-short','gap-short')){
        $taskBase=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq 'software8' -and $_.role -eq 'measured'})
        $taskChoice=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.profile -eq $taskConfig.selectedCandidate -and $_.role -eq 'measured'})
        if($taskBase.Count -lt 3 -or $taskChoice.Count -lt 3 -or $taskBase.Count -ne $taskChoice.Count){throw 'Need at least three complete paired short rounds in both scenarios'}
        foreach($taskCandidate in $taskChoice){foreach($taskReference in $taskBase){if(-not (Get-QualityGate $taskReference $taskCandidate).passed){throw 'A measured short trial fails quality/size/audio gate'}}}
        $taskBaseTime=Get-ComparisonStats @($taskBase | ForEach-Object {$_.totalMs});$taskChoiceTime=Get-ComparisonStats @($taskChoice | ForEach-Object {$_.totalMs})
        $taskGain=100*(1-$taskChoiceTime.median/$taskBaseTime.median)
        $taskGate=[pscustomobject]@{scenario=$taskScenario;baseline=$taskBaseTime;candidate=$taskChoiceTime;gainPercent=$taskGain;passed=($taskChoiceTime.maximum -lt $taskBaseTime.minimum -and $taskGain -ge $taskPlan.criteria.minTotalGainPercent)}
        $taskGates+=$taskGate
    }
    Save-ComparisonJson "$taskLogDir\full-gates.json" $taskGates
    if(@($taskGates | Where-Object {-not $_.passed}).Count){throw 'Short speed gain does not exceed declared threshold and observed variation; full comparison was not started'}
}
Push-Location -LiteralPath $ProjectRoot
try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1';$taskPlan=Get-ComparisonPlan
    Save-ComparisonJson "$taskLogDir\configuration.json" $taskConfig
    if($Mode -eq 'Prepare'){
        if(Test-Path -LiteralPath $taskExperiment){throw 'Prepare requires a new experiment directory'}
        Invoke-ComparisonProcess 'prepare-encoders' "$taskBuildDir\export-benchmark.exe" @('prepare-encoders',$taskConfig.source,$taskExperiment,"$($taskPlan.motionStartFrame)","$($taskPlan.shortFrames)") 40
        Save-ComparisonJson "$taskExperiment\plan.json" $taskPlan
        Save-ComparisonJson "$taskExperiment\snapshot.json" (Get-ComparisonSnapshot)
        Invoke-ComparisonProcess 'ffmpeg-version' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-version') 15
        Invoke-ComparisonProcess 'nvenc-options' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-hide_banner','-h','encoder=h264_nvenc') 15
        return
    }
    Assert-ComparisonSnapshot
    $taskManifest=Get-Content -LiteralPath "$taskExperiment\manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    if($taskManifest.experiment -ne 'h264-encoders' -or $taskManifest.sourceProbe.format.filename -ne $taskConfig.source){throw 'Wrong experiment manifest/source'}
    if($Mode -eq 'Inspect'){
        $taskImages=@();$taskIndex=0
        foreach($taskOffset in @(0,[int][Math]::Floor($taskPlan.shortFrames/3),[int][Math]::Floor(2*$taskPlan.shortFrames/3),($taskPlan.shortFrames-30))){
            $taskSeconds=($taskPlan.motionStartFrame+$taskOffset)/30.0;$taskAt=$taskSeconds.ToString('0.000000',[Globalization.CultureInfo]::InvariantCulture);$taskImage="$taskLogDir\motion-$taskIndex.png"
            Invoke-ComparisonProcess "inspect-$taskIndex" "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-nostdin','-n','-ss',$taskAt,'-i',$taskConfig.source,'-map','0:v:0','-an','-frames:v','1','-vf','scale=960:-2',$taskImage) 30
            $taskImages+=[pscustomobject]@{sourceSeconds=$taskSeconds;path=$taskImage};++$taskIndex
        }
        Save-ComparisonJson "$taskLogDir\motion-inspection.json" $taskImages
        return
    }
    if($taskConfig.motionConfirmed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.motionEvidence)){throw 'Inspect actual motion/detail, then provide motionConfirmed=true and motionEvidence'}
    if(Test-Path -LiteralPath "$taskExperiment\encoder-summary.json"){$script:taskTrials=@((Get-Content -LiteralPath "$taskExperiment\encoder-summary.json" -Raw -Encoding UTF8 | ConvertFrom-Json).trials)}
    if($Mode -eq 'Calibrate'){
        foreach($taskScenario in @('motion-short','gap-short')){foreach($taskProfile in @('software8')+$taskCandidateNames){Invoke-EncoderTrial "$taskScenario-calibration-$taskProfile" $taskScenario $taskProfile 'calibration' 0 -Frames}}
        return
    }
    Assert-SelectedCandidate
    if($Mode -eq 'Short'){
        $taskScenarios=if($taskConfig.shortScenario){@([string]$taskConfig.shortScenario)}else{@('motion-short','gap-short')}
        foreach($taskScenario in $taskScenarios){
            if($taskScenario -notin @('motion-short','gap-short')){throw 'shortScenario must be motion-short or gap-short'}
            foreach($taskProfile in @('software8',$taskConfig.selectedCandidate)){Invoke-EncoderTrial "$taskScenario-warmup-$taskProfile" $taskScenario $taskProfile 'warmup' 0}
            for($taskRound=1;$taskRound -le $taskPlan.repeats;++$taskRound){
                $taskOrder=if($taskRound%2){@('software8',$taskConfig.selectedCandidate)}else{@($taskConfig.selectedCandidate,'software8')}
                foreach($taskProfile in $taskOrder){$taskName='{0}-r{1:d2}-{2}' -f $taskScenario,$taskRound,$taskProfile;Invoke-EncoderTrial $taskName $taskScenario $taskProfile 'measured' $taskRound}
            }
        }
    } else {
        Assert-FullComparisonGate
        $taskRound=if($null -ne $taskConfig.fullRound){[int]$taskConfig.fullRound}else{1}
        if($taskRound -lt 1 -or $taskRound -gt 2){throw 'fullRound is limited to 1 or one justified reverse-order repeat 2'}
        $taskScenario=if($Mode -eq 'FullDirect'){'full-direct'}else{'full-gap'};$taskWarmup=if($Mode -eq 'FullDirect'){'motion-short'}else{'gap-short'}
        $taskOrder=if(($Mode -eq 'FullDirect') -eq ($taskRound%2 -eq 1)){@('software8',$taskConfig.selectedCandidate)}else{@($taskConfig.selectedCandidate,'software8')}
        foreach($taskProfile in $taskOrder){$taskName='{0}-r{1:d2}-warmup-{2}' -f $taskScenario,$taskRound,$taskProfile;Invoke-EncoderTrial $taskName $taskWarmup $taskProfile 'warmup' $taskRound}
        foreach($taskProfile in $taskOrder){$taskName='{0}-r{1:d2}-{2}' -f $taskScenario,$taskRound,$taskProfile;Invoke-EncoderTrial $taskName $taskScenario $taskProfile 'measured' $taskRound -Full}
    }
} finally {
    Save-ComparisonJson "$taskLogDir\process-results.json" @($script:taskProcesses)
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    Pop-Location
}
