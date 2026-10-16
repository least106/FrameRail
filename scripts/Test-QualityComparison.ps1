param(
    [ValidateSet('Prepare','Inspect','Short','Full')][string]$Mode='Prepare',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/quality-comparison-config.json',
    [string]$OutputDirectory=('.deps/logs/quality-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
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
$taskCodecs=@('libx264','h264_nvenc');$taskLevels=@('current','balanced','smaller')
Add-Type -TypeDefinition '
using System;
using System.Runtime.InteropServices;
public static class QualityComparisonLoad {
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
        if($Measure){$taskPrevious=[QualityComparisonLoad]::Read()}
        while(-not $taskProcess.WaitForExit(5000)){
            if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskTimedOut=$true;break}
            if($Measure){
                $taskCurrent=[QualityComparisonLoad]::Read();$taskDelta=$taskCurrent[1]-$taskPrevious[1]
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

function Get-QualityPlan {
    if(($null -ne $taskConfig.motionStartFrame -and $taskConfig.motionStartFrame -ne 9000) -or ($null -ne $taskConfig.shortFrames -and $taskConfig.shortFrames -ne 900)){throw 'This bounded experiment fixes motion at source frames 9000..9900 and gap source at 0..900'}
    [pscustomobject]@{schemaVersion=1;experiment='h264-quality';motionStartFrame=9000;shortFrames=900;
        codecs=$taskCodecs;levels=$taskLevels;softwareQuality=@(18,20,22);nvencQuality=@(20,22,24);
        criteria=[pscustomobject]@{balancedMinReductionPercent=10;balancedMaxPsnrDropDb=2;smallerMinReductionPercent=20;smallerVsBalancedMinReductionPercent=8;smallerMaxPsnrDropDb=3.5;minPsnrDb=38;maxWorstRgbRmseExclusive=8;maxPcmNormalizedExclusive=0.12;audioLagSamples=0};
        fixed='libx264 fast video threads8; NVENC p5 VBR HQ multipass disabled. Decoder/shared consumer threads2, real_time=-2, 1080p30 SDR BT709 yuv420p, AAC192k 48kHz stereo. Full frame count and decode are always retained.';
        sampling='Short: every30 frames plus cuts/effects/endpoints/thirds and PCM. Full: bounded picture-only points every1800 frames plus cuts/thirds/endpoints and exact project gap/motion coordinates; PCM not repeated over full file.';
        ordering='One export per scene/codec/level. Short motion: software then NVENC, each current/balanced/smaller. Gap: NVENC then software, each current/balanced/smaller. Full: fresh current then selected levels within each codec.';
        cache='No warmup, uncontrolled OS cache, no cache flush or CPU Sets/affinity/Process Lasso changes. Single times are descriptive, no speed gate or stable speed claim.';
        budgets=[pscustomobject]@{prepareSeconds=40;inspectImageSeconds=30;shortExportSeconds=300;fullExportSeconds=7000;exportKillGraceSeconds=30;shortComparisonSeconds=180;fullPictureComparisonSeconds=300};
        publication='No automatic publication. All 12 short outputs retained. Each candidate must pass both scenes and manual image review. Full exports only explicitly selected short-passing tiers with fresh same-codec current baseline. Full gates and distributed images still need manual review. Smaller is independent of balanced eligibility; short 8% compares its actual balanced candidate even if that candidate fails.'}
}
function Get-ComparisonSnapshot {
    $taskSource=Get-Item -LiteralPath $taskConfig.source;$taskFiles=@()
    foreach($taskPath in @("$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe","$PSScriptRoot\Test-QualityComparison.ps1","$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$PSScriptRoot\Invoke-IsolatedTests.ps1","$PSScriptRoot\Run-IsolatedTestJob.ps1","$taskExperiment\manifest.json","$taskExperiment\plan.json","$taskExperiment\motion-short.json","$taskExperiment\gap-short.json","$taskExperiment\full-direct.json","$taskExperiment\full-gap.json")){
        $taskFiles += [pscustomobject]@{path=[IO.Path]::GetFullPath($taskPath);sha256=(Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash}
    }
    [pscustomobject]@{schemaVersion=1;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;
        source=[pscustomobject]@{path=$taskSource.FullName;bytes=$taskSource.Length;modifiedUtc=$taskSource.LastWriteTimeUtc.ToString('o')};files=$taskFiles}
}
function Assert-ComparisonSnapshot {
    [void](Assert-IsolatedTestSession)
    $taskSaved=[IO.File]::ReadAllText("$taskExperiment\snapshot.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    $taskCurrent=Get-ComparisonSnapshot | ConvertTo-Json -Depth 12 -Compress
    if($taskCurrent -cne $taskSaved){throw 'Experiment identity/binary/script/project/source snapshot changed; use a new directory'}
    $taskSavedPlan=[IO.File]::ReadAllText("$taskExperiment\plan.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    if(($taskPlan | ConvertTo-Json -Depth 12 -Compress) -cne $taskSavedPlan){throw 'Predeclared experiment plan changed; use a new directory'}
}
function Save-QualitySummary {
    Save-ComparisonJson "$taskExperiment\quality-summary.json" ([pscustomobject]@{schemaVersion=1;experiment='h264-quality';plan="$taskExperiment\plan.json";snapshot="$taskExperiment\snapshot.json";
        account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;trials=@($script:taskTrials);
        automaticPublication=$false;manualVisualReviewRequired=$true;
        measurement='Diagnostic times exclude quality comparison. Single exports only; no speed inference. CPU/GPU/encoder telemetry is whole-system, not worker-attributed. Actual worker evidence and three CPU Sets captures are separate. No samples removed.'})
}
function Assert-QualityDiagnostic($Diagnostic,[string]$Codec,[string]$Level,[int]$Frames,[string]$Media) {
    $taskQuality=if($Codec -eq 'libx264'){18}else{20}
    if($Level -eq 'balanced'){$taskQuality+=2}elseif($Level -eq 'smaller'){$taskQuality+=4}
    $taskPreset=if($Codec -eq 'libx264'){'fast'}else{'p5'};$taskQualityMode=if($Codec -eq 'libx264'){'crf'}else{'cq'}
    if($Diagnostic.status -ne 'success' -or $Diagnostic.range[0] -ne 0 -or $Diagnostic.range[1] -ne $Frames){throw 'Export did not successfully validate the full expected range'}
    foreach($taskSettings in @($Diagnostic.settings,$Diagnostic.workerConfiguration)){
        if($taskSettings.vcodec -ne $Codec -or $taskSettings.qualityLevel -ne $Level -or $taskSettings.quality -ne $taskQuality -or $taskSettings.qualityMode -ne $taskQualityMode -or $taskSettings.preset -ne $taskPreset){throw 'Requested product quality differs from the actual worker configuration'}
        if($taskSettings.consumerThreads -ne 2 -or $taskSettings.decoderThreads -ne 2 -or $taskSettings.real_time -ne -2){throw 'Unrelated scheduling setting changed'}
    }
    if($Diagnostic.settings.requestedQuality -ne $Level -or $Diagnostic.settings.configurationSource -ne 'product-quality' -or $null -ne $Diagnostic.settings.requestedH264Threads -or $null -ne $Diagnostic.settings.requestedNvencSettings){throw 'Expected explicit product-quality path, not an experimental override'}
    $taskEvidence=$Diagnostic.encoderEvidence
    if($Codec -eq 'libx264'){
        if($Diagnostic.settings.videoEncoderThreads -ne 8 -or $taskEvidence.available -ne $true -or $taskEvidence.threads -ne 8 -or $taskEvidence.crf -ne $taskQuality){throw 'Actual x264 SEI does not confirm CRF/threads'}
    }else{
        $taskActual=$taskEvidence.encoderOptionsAtClose
        if($taskEvidence.available -ne $true -or $taskEvidence.codec -ne 'h264_nvenc' -or $taskEvidence.codecOpenAtClose -ne $true -or $taskEvidence.acceptedSendCallsAtClose -lt $Frames -or $taskActual.cq -ne $taskQuality -or $taskActual.presetName -ne 'p5' -or $taskActual.rcName -ne 'vbr' -or $taskActual.tuneName -ne 'hq' -or $taskActual.multipassName -ne 'disabled'){throw 'Actual initialized NVENC context does not confirm CQ/preset/configuration'}
    }
    $taskVideo=@($Diagnostic.outputProbe.streams | Where-Object {$_.codec_type -eq 'video'});$taskAudio=@($Diagnostic.outputProbe.streams | Where-Object {$_.codec_type -eq 'audio'})
    if($taskVideo.Count -ne 1 -or $taskAudio.Count -ne 1 -or $taskVideo[0].nb_read_frames -ne "$Frames" -or $taskVideo[0].codec_name -ne 'h264' -or $taskVideo[0].width -ne 1920 -or $taskVideo[0].height -ne 1080 -or $taskVideo[0].avg_frame_rate -ne '30/1' -or $taskVideo[0].pix_fmt -ne 'yuv420p' -or $taskVideo[0].color_space -ne 'bt709' -or $taskVideo[0].color_transfer -ne 'bt709' -or $taskVideo[0].color_primaries -ne 'bt709' -or $taskAudio[0].codec_name -ne 'aac' -or $taskAudio[0].sample_rate -ne '48000' -or $taskAudio[0].channels -ne 2){throw 'Output frame count or fixed video/audio specification mismatch'}
    foreach($taskName in @('encode','frame_count','decode_check')){
        $taskPhase=@($Diagnostic.phases | Where-Object {$_.name -eq $taskName})
        if($taskPhase.Count -ne 1 -or $taskPhase[0].elapsedMs -le 0 -or $taskPhase[0].result -ne 'complete'){throw "Missing successful $taskName phase"}
    }
    $taskSum=($Diagnostic.phases | Measure-Object -Property elapsedMs -Sum).Sum
    if($Diagnostic.totalMs -ne $taskSum -or $Diagnostic.phaseSumMs -ne $taskSum -or $Diagnostic.outputBytes -le 0 -or $Diagnostic.outputBytes -ne (Get-Item -LiteralPath $Media).Length){throw 'Stage sum or output byte count mismatch'}
}
function Invoke-QualityTrial([string]$Scenario,[string]$Codec,[string]$Level,[switch]$Full) {
    Assert-ComparisonSnapshot
    $taskName="$Scenario-$Codec-$Level";$taskMedia="$taskExperiment\$taskName.mkv";$taskResult="$taskExperiment\$taskName-result.json";$taskComparison="$taskExperiment\$taskName-comparison.json";$taskProject="$taskExperiment\$Scenario.json"
    if((Test-Path -LiteralPath $taskMedia) -or (Test-Path -LiteralPath $taskResult) -or @($script:taskTrials | Where-Object {$_.name -eq $taskName}).Count){throw "Trial already exists: $taskName"}
    $taskBudget=if($Full){$taskPlan.budgets.fullExportSeconds}else{$taskPlan.budgets.shortExportSeconds}
    $taskFrameCount=if($Full){$taskManifest.fullSourceFrames+30}else{$taskPlan.shortFrames+$(if($Scenario -eq 'gap-short'){30}else{0})}
    $taskTrial=[ordered]@{name=$taskName;scenario=$Scenario;codec=$Codec;qualityLevel=$Level;status='running';project=$taskProject;expectedFrames=$taskFrameCount;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;
        projectSha256=(Get-FileHash -LiteralPath $taskProject -Algorithm SHA256).Hash;output=$taskMedia;runnerResult=$taskResult;logs=(Join-Path $taskLogDir $taskName);taskId=$null;error=$null}
    try {
        Invoke-ComparisonProcess $taskName "$taskBuildDir\export-benchmark.exe" @('run',$taskProject,$taskMedia,$taskResult,"$taskBudget",'--codec',$Codec,'--quality',$Level) ($taskBudget+$taskPlan.budgets.exportKillGraceSeconds) -Measure
        $taskRunner=[IO.File]::ReadAllText($taskResult) | ConvertFrom-Json
        $taskDiagnostic=[IO.File]::ReadAllText($taskRunner.diagnostic) | ConvertFrom-Json
        $taskTrial.diagnostic=$taskRunner.diagnostic;$taskTrial.taskId=$taskDiagnostic.taskId
        $taskTrial.diagnosticSha256=(Get-FileHash -LiteralPath $taskRunner.diagnostic -Algorithm SHA256).Hash
        Assert-QualityDiagnostic $taskDiagnostic $Codec $Level $taskFrameCount $taskMedia
        $taskTrial.encodeMs=@($taskDiagnostic.phases | Where-Object {$_.name -eq 'encode'})[0].elapsedMs
        $taskTrial.totalMs=$taskDiagnostic.totalMs;$taskTrial.phases=$taskDiagnostic.phases;$taskTrial.outputBytes=$taskDiagnostic.outputBytes
        $taskTrial.settings=$taskDiagnostic.settings;$taskTrial.workerConfiguration=$taskDiagnostic.workerConfiguration;$taskTrial.encoderEvidence=$taskDiagnostic.encoderEvidence
        $taskTrial.workerStartContext=$taskDiagnostic.workerStartContext;$taskTrial.workerFirstFrameContext=$taskDiagnostic.workerFirstFrameContext;$taskTrial.workerEncodedContext=$taskDiagnostic.workerEncodedContext
        $taskTrial.framesDirectory="$taskExperiment\$taskName-frames"
        $taskCompareArgs=@($taskProject,$taskMedia,'0',"$taskFrameCount",$taskComparison,'--frames-dir',$taskTrial.framesDirectory)
        $taskCompareBudget=$taskPlan.budgets.shortComparisonSeconds
        if($Full){$taskCompareArgs+='--sparse-pictures';$taskCompareBudget=$taskPlan.budgets.fullPictureComparisonSeconds}
        try {Invoke-ComparisonProcess "$taskName-compare" "$taskBuildDir\verify-export.exe" $taskCompareArgs $taskCompareBudget}
        catch {
            # A saved tolerance failure is a measured candidate result. Runtime failures still abort and remain visible.
            $taskLast=$script:taskProcesses[-1]
            if($taskLast.cleanupError -or $taskLast.timedOut -or -not (Test-Path -LiteralPath $taskComparison)){throw}
            $taskPartial=[IO.File]::ReadAllText($taskComparison) | ConvertFrom-Json
            if($taskPartial.pictureTolerancePassed -ne $false){throw}
            $taskTrial.comparisonRejected=$_.Exception.Message
        }
        $taskTrial.comparison=$taskComparison;$taskTrial.quality=[IO.File]::ReadAllText($taskComparison) | ConvertFrom-Json
        $taskTrial.comparisonSha256=(Get-FileHash -LiteralPath $taskComparison -Algorithm SHA256).Hash
        $taskTrial.status=if($taskTrial.comparisonRejected){'quality-rejected'}else{'success'}
    } catch {
        $taskTrial.status='failed';$taskTrial.error=$_.Exception.Message
        try {
            $taskDiagnosticPath=$null
            if(Test-Path -LiteralPath $taskResult){$taskDiagnosticPath=([IO.File]::ReadAllText($taskResult) | ConvertFrom-Json).diagnostic}
            elseif(Test-Path -LiteralPath (Join-Path $taskTrial.logs 'stdout.txt')){
                $taskLine=@([IO.File]::ReadAllLines((Join-Path $taskTrial.logs 'stdout.txt')) | Where-Object {$_ -like 'diagnostic=*'}) | Select-Object -Last 1
                if($taskLine){$taskDiagnosticPath=$taskLine.Substring(11)}
            }
            if($taskDiagnosticPath){$taskTrial.diagnostic=$taskDiagnosticPath;$taskTrial.taskId=([IO.File]::ReadAllText($taskDiagnosticPath) | ConvertFrom-Json).taskId}
        } catch {$taskTrial.diagnosticReadError=$_.Exception.Message}
        throw
    } finally {
        $taskTrial.load=Join-Path $taskTrial.logs 'load.json'
        if(Test-Path -LiteralPath $taskTrial.load){
            try {$taskLoads=@([IO.File]::ReadAllText($taskTrial.load) | ConvertFrom-Json);$taskTrial.systemCpuPercent=Get-ComparisonStats @($taskLoads | Where-Object {$null -ne $_.systemCpuPercent} | ForEach-Object {$_.systemCpuPercent})}
            catch {$taskTrial.loadReadError=$_.Exception.Message}
        }
        $script:taskTrials += [pscustomobject]$taskTrial
        Save-QualitySummary
    }
}
function Get-TierGate($Baseline,$Candidate,$Balanced,[switch]$Full) {
    $taskValid=$Baseline -and $Candidate -and $Baseline.status -eq 'success' -and $Candidate.status -eq 'success' -and $Baseline.quality -and $Candidate.quality
    if(-not $taskValid){return [pscustomobject]@{passed=$false;reason='Missing successful baseline/candidate picture and integrity evidence'}}
    if($Baseline.codec -ne $Candidate.codec -or $Baseline.scenario -ne $Candidate.scenario -or $Baseline.qualityLevel -ne 'current' -or $Candidate.qualityLevel -notin @('balanced','smaller')){throw 'Tier comparison must use current and candidate of the same codec and scenario'}
    foreach($taskQ in @($Baseline.quality,$Candidate.quality)){
        foreach($taskField in @('sampledRgbPsnrDb','sampledRgbRmse','worstRgbRmse','frames','comparisonMode','audioCompared')){
            if($null -eq $taskQ.PSObject.Properties[$taskField]){return [pscustomobject]@{passed=$false;reason="Missing quality report field: $taskField"}}
        }
        if(@($taskQ.frames).Count -lt 2 -or $taskQ.worstRgbRmse -lt 0 -or $taskQ.sampledRgbRmse -lt 0 -or ($null -eq $taskQ.sampledRgbPsnrDb -and $taskQ.sampledRgbRmse -ne 0)){return [pscustomobject]@{passed=$false;reason='Invalid sampled picture metrics'}}
    }
    $taskPsnrDrop=if($null -eq $Baseline.quality.sampledRgbPsnrDb){if($null -eq $Candidate.quality.sampledRgbPsnrDb){0}else{[double]::PositiveInfinity}}else{if($null -eq $Candidate.quality.sampledRgbPsnrDb){[double]::NegativeInfinity}else{$Baseline.quality.sampledRgbPsnrDb-$Candidate.quality.sampledRgbPsnrDb}}
    $taskReduction=100*(1-$Candidate.outputBytes/[double]$Baseline.outputBytes)
    $taskSmaller=$Candidate.qualityLevel -eq 'smaller'
    $taskMinReduction=if($taskSmaller){$taskPlan.criteria.smallerMinReductionPercent}else{$taskPlan.criteria.balancedMinReductionPercent}
    $taskMaxDrop=if($taskSmaller){$taskPlan.criteria.smallerMaxPsnrDropDb}else{$taskPlan.criteria.balancedMaxPsnrDropDb}
    $taskPsnrPass=$null -eq $Candidate.quality.sampledRgbPsnrDb -or $Candidate.quality.sampledRgbPsnrDb -ge $taskPlan.criteria.minPsnrDb
    $taskSamePoints=(@($Baseline.quality.frames | ForEach-Object {$_.projectFrame}) -join ',') -ceq (@($Candidate.quality.frames | ForEach-Object {$_.projectFrame}) -join ',')
    $taskAudioPass=$true;$taskSamplingModePass=$true
    if($Full){
        $taskSamplingModePass=$Baseline.quality.comparisonMode -eq 'distributed-pictures-only' -and $Candidate.quality.comparisonMode -eq 'distributed-pictures-only' -and $Baseline.quality.audioCompared -eq $false -and $Candidate.quality.audioCompared -eq $false
    }else{
        foreach($taskQ in @($Baseline.quality,$Candidate.quality)){
            if($taskQ.comparisonMode -ne 'pictures-and-pcm' -or $taskQ.audioCompared -ne $true -or $taskQ.audioLagSamples -ne 0 -or @($taskQ.audioWindows).Count -eq 0 -or @($taskQ.audioWindows | Where-Object {$_.normalizedRmse -ge $taskPlan.criteria.maxPcmNormalizedExclusive}).Count){$taskAudioPass=$false}
        }
    }
    $taskAdjacentReduction=$null;$taskAdjacentPass=$true;$taskAdjacentApplies=$taskSmaller -and (-not $Full -or $null -ne $Balanced)
    if($taskAdjacentApplies){
        if(-not $Balanced -or $Balanced.outputBytes -le 0 -or $Balanced.codec -ne $Candidate.codec -or $Balanced.scenario -ne $Candidate.scenario){$taskAdjacentPass=$false}
        else{$taskAdjacentReduction=100*(1-$Candidate.outputBytes/[double]$Balanced.outputBytes);$taskAdjacentPass=100*($Balanced.outputBytes-$Candidate.outputBytes) -ge $taskPlan.criteria.smallerVsBalancedMinReductionPercent*$Balanced.outputBytes}
    }
    $taskPicturePass=$Candidate.quality.worstRgbRmse -lt $taskPlan.criteria.maxWorstRgbRmseExclusive -and $Baseline.quality.worstRgbRmse -lt $taskPlan.criteria.maxWorstRgbRmseExclusive
    [pscustomobject]@{codec=$Candidate.codec;qualityLevel=$Candidate.qualityLevel;scenario=$Candidate.scenario;baselineTaskId=$Baseline.taskId;candidateTaskId=$Candidate.taskId;
        reductionPercent=$taskReduction;minReductionPercent=$taskMinReduction;psnrDropDb=$taskPsnrDrop;maxPsnrDropDb=$taskMaxDrop;candidatePsnrDb=$Candidate.quality.sampledRgbPsnrDb;minPsnrDb=$taskPlan.criteria.minPsnrDb;
        smallerVsBalancedReductionPercent=$taskAdjacentReduction;adjacentGateApplies=$taskAdjacentApplies;adjacentGatePassed=$taskAdjacentPass;audioCompared=(-not $Full);audioGatePassed=$taskAudioPass;samePicturePoints=$taskSamePoints;
        manualReviewRequired=$true;passed=(100*($Baseline.outputBytes-$Candidate.outputBytes) -ge $taskMinReduction*$Baseline.outputBytes -and $taskPsnrDrop -le $taskMaxDrop -and $taskPsnrPass -and $taskPicturePass -and $taskAudioPass -and $taskSamePoints -and $taskSamplingModePass -and $taskAdjacentPass)}
}
function Get-QualityGates([switch]$Full) {
    $taskScenarios=if($Full){@('full-gap')}else{@('motion-short','gap-short')}
    foreach($taskCodec in $taskCodecs){foreach($taskScenario in $taskScenarios){
        $taskGroup=@($script:taskTrials | Where-Object {$_.codec -eq $taskCodec -and $_.scenario -eq $taskScenario})
        if($Full -and $taskGroup.Count -eq 0){continue}
        $taskBase=@($taskGroup | Where-Object {$_.qualityLevel -eq 'current'}) | Select-Object -First 1
        $taskBalanced=@($taskGroup | Where-Object {$_.qualityLevel -eq 'balanced'}) | Select-Object -First 1
        foreach($taskLevel in @('balanced','smaller')){
            $taskCandidate=@($taskGroup | Where-Object {$_.qualityLevel -eq $taskLevel}) | Select-Object -First 1
            if($Full -and -not $taskCandidate){continue}
            $taskGate=Get-TierGate $taskBase $taskCandidate $taskBalanced -Full:$Full
            [pscustomobject]@{codec=$taskCodec;scenario=$taskScenario;qualityLevel=$taskLevel;passed=$taskGate.passed;detail=$taskGate}
        }
    }}
}
function Assert-QualityTrialRecord($Trial) {
    if($Trial.status -notin @('success','quality-rejected')){throw 'Unresolved runtime failure in experiment; preserve it and use a new accepted experiment'}
    if((Get-FileHash -LiteralPath $Trial.comparison -Algorithm SHA256).Hash -ne $Trial.comparisonSha256 -or (Get-FileHash -LiteralPath $Trial.diagnostic -Algorithm SHA256).Hash -ne $Trial.diagnosticSha256){throw 'Saved comparison/diagnostic changed since its trial'}
    $taskQuality=[IO.File]::ReadAllText($Trial.comparison) | ConvertFrom-Json
    if(($taskQuality | ConvertTo-Json -Depth 12 -Compress) -cne ($Trial.quality | ConvertTo-Json -Depth 12 -Compress)){throw 'Summary quality differs from its original comparison report'}
    $taskDiagnostic=[IO.File]::ReadAllText($Trial.diagnostic) | ConvertFrom-Json
    Assert-QualityDiagnostic $taskDiagnostic $Trial.codec $Trial.qualityLevel $Trial.expectedFrames $Trial.output
    if($Trial.taskId -ne $taskDiagnostic.taskId -or $Trial.outputBytes -ne $taskDiagnostic.outputBytes -or $Trial.totalMs -ne $taskDiagnostic.totalMs){throw 'Summary values differ from original diagnostic'}
}
function Assert-QualitySelection {
    if($script:taskTrials.Count -lt 12 -or @($script:taskTrials | Where-Object {$_.scenario -in @('motion-short','gap-short')}).Count -ne 12){throw 'Keep all 12 short trials before selecting any full candidates'}
    foreach($taskScenario in @('motion-short','gap-short')){foreach($taskCodec in $taskCodecs){foreach($taskLevel in $taskLevels){
        $taskMatch=@($script:taskTrials | Where-Object {$_.scenario -eq $taskScenario -and $_.codec -eq $taskCodec -and $_.qualityLevel -eq $taskLevel})
        if($taskMatch.Count -ne 1){throw 'Each short scene/codec/quality must have exactly one retained trial'}
        Assert-QualityTrialRecord $taskMatch[0]
    }}}
    $taskGates=@(Get-QualityGates);Save-ComparisonJson "$taskExperiment\short-gates.json" $taskGates
    if($taskConfig.shortReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.visualReviewEvidence)){throw 'Full requires explicit shortReviewed=true and manual visualReviewEvidence'}
    $taskSelected=[ordered]@{};$taskCount=0
    foreach($taskCodec in $taskCodecs){
        $taskLevelsSelected=@($taskConfig.selectedLevels.$taskCodec)
        if($taskLevelsSelected.Count -eq 1 -and $null -eq $taskLevelsSelected[0]){$taskLevelsSelected=@()}
        if(@($taskLevelsSelected | Select-Object -Unique).Count -ne $taskLevelsSelected.Count -or @($taskLevelsSelected | Where-Object {$_ -notin @('balanced','smaller')}).Count){throw 'Select unique named product tiers; current is added automatically'}
        $taskSelected[$taskCodec]=@(@('balanced','smaller') | Where-Object {$_ -in $taskLevelsSelected})
        foreach($taskLevel in $taskLevelsSelected){
            $taskCandidateGates=@($taskGates | Where-Object {$_.codec -eq $taskCodec -and $_.qualityLevel -eq $taskLevel})
            if($taskCandidateGates.Count -ne 2 -or @($taskCandidateGates | Where-Object {-not $_.passed}).Count){throw "Cannot select $taskCodec/${taskLevel}: both short scenes must pass all fixed gates"}
            ++$taskCount
        }
    }
    if($taskCount -eq 0){throw 'No qualified tier selected for full validation; keep current without new media tests'}
    $taskSelection=[pscustomobject]@{selectedLevels=[pscustomobject]$taskSelected;visualReviewEvidence=[string]$taskConfig.visualReviewEvidence;shortGatesSha256=(Get-FileHash -LiteralPath "$taskExperiment\short-gates.json" -Algorithm SHA256).Hash}
    if(Test-Path -LiteralPath "$taskExperiment\selection.json"){
        $taskSaved=[IO.File]::ReadAllText("$taskExperiment\selection.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
        if(($taskSelection | ConvertTo-Json -Depth 12 -Compress) -cne $taskSaved){throw 'Selection is locked; use a fresh experiment for changed tiers/review evidence'}
    }else{Save-ComparisonJson "$taskExperiment\selection.json" $taskSelection}
    return $taskSelection
}
Push-Location -LiteralPath $ProjectRoot
try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1';$taskPlan=Get-QualityPlan
    Save-ComparisonJson "$taskLogDir\configuration.json" $taskConfig
    if($Mode -eq 'Prepare'){
        if(Test-Path -LiteralPath $taskExperiment){throw 'Prepare requires a new experiment directory'}
        Invoke-ComparisonProcess 'prepare-quality' "$taskBuildDir\export-benchmark.exe" @('prepare-quality',$taskConfig.source,$taskExperiment,'9000','900') $taskPlan.budgets.prepareSeconds
        Save-ComparisonJson "$taskExperiment\plan.json" $taskPlan
        Save-ComparisonJson "$taskExperiment\snapshot.json" (Get-ComparisonSnapshot)
        Invoke-ComparisonProcess 'ffmpeg-version' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-version') 15
        Invoke-ComparisonProcess 'nvenc-options' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-hide_banner','-h','encoder=h264_nvenc') 15
        return
    }
    Assert-ComparisonSnapshot
    $taskManifest=[IO.File]::ReadAllText("$taskExperiment\manifest.json") | ConvertFrom-Json
    if($taskManifest.experiment -ne 'h264-quality' -or $taskManifest.sourceProbe.format.filename -ne $taskConfig.source -or $taskManifest.motionSourceStartFrame -ne 9000 -or $taskManifest.shortSourceFrames -ne 900 -or $taskManifest.gapStart -ne 240 -or $taskManifest.gapFrames -ne 30){throw 'Wrong quality experiment manifest/source/windows'}
    if($Mode -eq 'Inspect'){
        $taskImages=@();$taskIndex=0
        foreach($taskSeconds in @(300,310,320,329)){
            $taskImage="$taskLogDir\motion-$taskIndex.png"
            Invoke-ComparisonProcess "inspect-$taskIndex" "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-nostdin','-n','-ss',"$taskSeconds",'-i',$taskConfig.source,'-map','0:v:0','-an','-frames:v','1','-vf','scale=960:-2',$taskImage) $taskPlan.budgets.inspectImageSeconds
            $taskImages+=[pscustomobject]@{sourceSeconds=$taskSeconds;path=$taskImage};++$taskIndex
        }
        Save-ComparisonJson "$taskLogDir\motion-inspection.json" $taskImages
        return
    }
    if($taskConfig.motionConfirmed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.motionEvidence)){throw 'Inspect actual motion/detail, then provide motionConfirmed=true and motionEvidence'}
    if(Test-Path -LiteralPath "$taskExperiment\quality-summary.json"){$script:taskTrials=@(([IO.File]::ReadAllText("$taskExperiment\quality-summary.json") | ConvertFrom-Json).trials)}
    if($Mode -eq 'Short'){
        foreach($taskScenario in @('motion-short','gap-short')){
            $taskOrder=if($taskScenario -eq 'motion-short'){$taskCodecs}else{@('h264_nvenc','libx264')}
            foreach($taskCodec in $taskOrder){foreach($taskLevel in $taskLevels){Invoke-QualityTrial $taskScenario $taskCodec $taskLevel}}
        }
        $taskGates=@(Get-QualityGates);Save-ComparisonJson "$taskExperiment\short-gates.json" $taskGates
        Write-Host "Short measurements complete. Numeric candidate gates passed: $(@($taskGates | Where-Object {$_.passed}).Count)/8. All candidates retained; explicit selection and manual image review required."
    }else{
        $taskSelection=Assert-QualitySelection
        $taskFullCodecs=if($taskConfig.fullCodec){@([string]$taskConfig.fullCodec)}else{$taskCodecs}
        foreach($taskCodec in $taskFullCodecs){
            if($taskCodec -notin $taskCodecs){throw 'fullCodec must be libx264 or h264_nvenc'}
            $taskSelected=@($taskSelection.selectedLevels.$taskCodec)
            if($taskSelected.Count -eq 0){continue}
            foreach($taskLevel in @('current')+$taskSelected){Invoke-QualityTrial 'full-gap' $taskCodec $taskLevel -Full}
        }
        $taskGates=@(Get-QualityGates -Full);Save-ComparisonJson "$taskExperiment\full-gates.json" $taskGates
        Write-Host "Full measurements complete. Numeric candidate gates passed: $(@($taskGates | Where-Object {$_.passed}).Count)/$($taskGates.Count). Sparse images and CPU Sets/conditions require review; full PCM was not compared; no automatic publication."
    }
} finally {
    Save-ComparisonJson "$taskLogDir\process-results.json" @($script:taskProcesses)
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    Pop-Location
}
