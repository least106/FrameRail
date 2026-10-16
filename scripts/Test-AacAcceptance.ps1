param(
    [ValidateSet('Short','Full')][string]$Mode='Short',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/aac-acceptance-config.json'
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskSessionContext=Assert-IsolatedTestSession;$taskSession=$taskSessionContext.Id
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskConfig=([IO.File]::ReadAllText([IO.Path]::Combine($ProjectRoot,$Configuration)) | ConvertFrom-Json)
$taskExperiment=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,[string]$taskConfig.directory))
$taskAllowedRoot=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,'.deps/aac-acceptance')).TrimEnd('\')+'\'
if(-not $taskExperiment.StartsWith($taskAllowedRoot,[StringComparison]::OrdinalIgnoreCase)){throw 'Acceptance output must be under .deps/aac-acceptance'}
$taskLogDir=Join-Path $taskExperiment ('jobs\'+$env:FRAMERAI_TEST_JOB_ID)
$taskProcesses=@();$taskTrials=@();$taskBoundFiles=@();$taskSources=@();$taskBaselineMedia=@();$taskCleanupUnsafe=$false
$taskGpuEncoderState='unknown';$taskGpu=Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
$taskSavedAudio=$env:SDL_AUDIODRIVER;$taskSavedScale=$env:QT_SCALE_FACTOR
$taskSavedTapDirectory=$env:FRAMERAI_AAC_TAP_DIRECTORY;$taskSavedTapSamples=$env:FRAMERAI_AAC_TAP_SAMPLES
$taskPlan=[pscustomobject]@{schemaVersion=1;experiment='production-aac320-acceptance';audioBitrate=320000;
 criteria=[pscustomobject]@{maxWorstRgbRmseExclusive=8;maxPcmNormalizedExclusive=0.12;maxSilentAbsoluteRmseExclusive=0.00001;fullPicturePoints=29};
 profiles=@(
 [pscustomobject]@{name='head-libx264-current-mp4';project='full';codec='libx264';qualityLevel='current';container='mp4';start=0;end=60},
 [pscustomobject]@{name='mixed-libx264-current-mp4';project='mixed';codec='libx264';qualityLevel='current';container='mp4';start=0;end=930},
 [pscustomobject]@{name='mixed-libx264-current-mkv';project='mixed';codec='libx264';qualityLevel='current';container='mkv';start=0;end=930},
 [pscustomobject]@{name='range-libx264-current-mp4';project='mixed';codec='libx264';qualityLevel='current';container='mp4';start=90;end=840},
 [pscustomobject]@{name='mixed-h264_nvenc-current-mp4';project='mixed';codec='h264_nvenc';qualityLevel='current';container='mp4';start=0;end=930});
 budgets=[pscustomobject]@{shortExportSeconds=300;shortComparisonSeconds=240;fullExportSeconds=6300;fullComparisonSeconds=480;exportKillGraceSeconds=30;packetSumSeconds=120};
 scope='Fixed five short product exports and at most one full software/currentMP4 after all short gates and hash-bound review. No shifted PCM, changed threshold, candidate override, or automatic publication.'}
Add-Type -TypeDefinition '
using System;
using System.Runtime.InteropServices;
public static class Mp4ExportLoad {
 [DllImport("kernel32.dll")] static extern bool GetSystemTimes(out long idle,out long kernel,out long user);
 public static long[] Read(){long i,k,u;if(!GetSystemTimes(out i,out k,out u))throw new Exception("GetSystemTimes failed");return new long[]{i,k+u};}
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
    Assert-ComparisonSnapshot
    if($script:taskCleanupUnsafe){throw 'Previous child cleanup failed'}
    $taskDirectory=Join-Path $taskLogDir $Name
    if(Test-Path -LiteralPath $taskDirectory){throw 'Process output already exists'}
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
        if($Measure){$taskPrevious=[Mp4ExportLoad]::Read()}
        while(-not $taskProcess.WaitForExit(5000)){
            if($taskWatch.Elapsed.TotalSeconds -gt $Seconds){$taskTimedOut=$true;break}
            if($Measure){
                $taskCurrent=[Mp4ExportLoad]::Read();$taskDelta=$taskCurrent[1]-$taskPrevious[1]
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
            catch {$taskCleanupError=$_.Exception.Message;$script:taskCleanupUnsafe=$true}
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

function Get-AcceptanceFile([string]$Path) {
    if(-not [IO.Path]::IsPathRooted($Path) -or -not (Test-Path -LiteralPath $Path -PathType Leaf)){throw "Missing absolute evidence: $Path"}
    [pscustomobject]@{path=[IO.Path]::GetFullPath($Path);sha256=(Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash;bytes=(Get-Item -LiteralPath $Path).Length}
}
function Assert-AcceptanceFile($Evidence) {
    if(-not $Evidence -or [string]$Evidence.sha256 -notmatch '^[a-fA-F0-9]{64}$'){throw 'Expected path+SHA256 evidence'}
    $taskFile=Get-AcceptanceFile $Evidence.path
    if($taskFile.sha256 -ne $Evidence.sha256){throw "Evidence changed: $($Evidence.path)"}
    return $taskFile
}
function Get-ComparisonSnapshot {
    $taskFiles=@();foreach($taskFile in $taskBoundFiles){$taskFiles+=Assert-AcceptanceFile $taskFile}
    foreach($taskPath in @($PSCommandPath,"$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$PSScriptRoot\Invoke-IsolatedTests.ps1","$PSScriptRoot\Run-IsolatedTestJob.ps1","$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe","$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe","$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe","$MltPrefix\lib\mlt\mltavformat.dll","$MltPrefix\bin\mlt-7.dll","$MltPrefix\bin\mlt++-7.dll")){$taskFiles+=Get-AcceptanceFile $taskPath}
    foreach($taskSource in $taskSources){$taskItem=Get-Item -LiteralPath $taskSource.path;if($taskItem.Length -ne $taskSource.bytes -or [Math]::Abs(($taskItem.LastWriteTimeUtc-([DateTimeOffset]$taskSource.modifiedUtc).UtcDateTime).TotalMilliseconds) -ge 1){throw "Source metadata changed: $($taskSource.path)"}}
    foreach($taskMedia in $taskBaselineMedia){$taskItem=Get-Item -LiteralPath $taskMedia.path;if($taskItem.Length -ne $taskMedia.bytes -or $taskItem.LastWriteTimeUtc.ToString('o') -ne $taskMedia.modifiedUtc){throw 'Baseline media changed'}}
    [pscustomobject]@{schemaVersion=1;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;files=$taskFiles;sources=$taskSources;baselineMedia=$taskBaselineMedia}
}
function Assert-ComparisonSnapshot {
    [void](Assert-IsolatedTestSession)
    $taskSaved=[IO.File]::ReadAllText("$taskExperiment\snapshot.json") | ConvertFrom-Json | ConvertTo-Json -Depth 20 -Compress
    if((Get-ComparisonSnapshot | ConvertTo-Json -Depth 20 -Compress) -cne $taskSaved){throw 'Acceptance snapshot/identity changed; use a new directory'}
    $taskSavedPlan=[IO.File]::ReadAllText("$taskExperiment\plan.json") | ConvertFrom-Json | ConvertTo-Json -Depth 20 -Compress
    if(($taskPlan | ConvertTo-Json -Depth 20 -Compress) -cne $taskSavedPlan){throw 'Fixed acceptance plan changed'}
}
function Save-AcceptanceSummary {
    Save-ComparisonJson "$taskExperiment\summary.json" ([pscustomobject]@{schemaVersion=1;experiment='production-aac320-acceptance';snapshot="$taskExperiment\snapshot.json";plan="$taskExperiment\plan.json";account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;trials=@($script:taskTrials);processes=@($script:taskProcesses);note='Original strict stereo gates and reference PCM retained. Full sampled audio covers only head/middle/tail2sec; all frames/streams separately counted and decoded.'})
}
function Assert-ReferencePcm($Report,$Profile,[switch]$Full) {
    $taskOriginal=if($Profile.project -eq 'full'){$taskOriginalFull}else{$taskOriginalShort}
    # Range90..840 has its own strict reference; unchanged original full/whole-reference hashes apply to matching samples only.
    if($Profile.start -ne 0){return}
    foreach($taskSlice in $Report.audioSlices){
        $taskOld=@($taskOriginal.audioSlices | Where-Object {$_.firstOutputFrame -eq $taskSlice.firstOutputFrame})
        if($taskOld.Count -ne 1){throw 'Missing original reference for these exact samples'}
        if($taskOld[0].referenceSamples -ne $taskSlice.referenceSamples -or (Get-FileHash -LiteralPath $taskOld[0].referencePcmPath).Hash -ne (Get-FileHash -LiteralPath $taskSlice.referencePcmPath).Hash){throw 'Reference PCM changed from the original failed case'}
        $taskOldWindows=@($taskOld[0].windows | ForEach-Object {"$($_.channel):$($_.centerSample):$($_.samples)"} | Sort-Object)
        $taskNewWindows=@($taskSlice.windows | ForEach-Object {"$($_.channel):$($_.centerSample):$($_.samples)"} | Sort-Object)
        if(($taskOldWindows -join ',') -ne ($taskNewWindows -join ',')){throw 'Original PCM acceptance windows were changed or omitted'}
    }
}
function Get-AudioPayload([string]$Name,[string]$Media) {
    Invoke-ComparisonProcess $Name "$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe" @('-v','error','-select_streams','a:0','-show_packets','-show_entries','packet=size:packet_side_data=','-of','csv=p=0',$Media) 120
    [long]$taskBytes=0;[long]$taskPackets=0
    foreach($taskLine in [IO.File]::ReadAllLines("$taskLogDir\$Name\stdout.txt")){
        if([string]::IsNullOrWhiteSpace($taskLine)){continue}
        $taskFirst=($taskLine -split ',')[0]
        if($taskFirst -notmatch '^\d+$'){throw 'Invalid audio packet-size row'}
        $taskBytes+=[long]$taskFirst;$taskPackets++
    }
    if($taskPackets -lt 1 -or $taskBytes -lt 1){throw 'No compressed AAC payload counted'}
    [pscustomobject]@{media=$Media;packets=$taskPackets;audioPayloadBytes=$taskBytes;totalFileBytes=(Get-Item -LiteralPath $Media).Length;packetList=(Get-AcceptanceFile "$taskLogDir\$Name\stdout.txt");note='Sum of encoded audio packet sizes; container overhead excluded. CSV side-data columns do not contribute to packet bytes.'}
}
function Assert-AcceptanceDiagnostic($Diagnostic,$Profile,[string]$Media) {
    $taskCodec=$Profile.codec;$taskLevel=$Profile.qualityLevel;$taskFrames=$Profile.end-$Profile.start
    $taskQuality=if($taskCodec -eq 'libx264'){18}else{20};if($taskLevel -eq 'balanced'){$taskQuality+=2}elseif($taskLevel -eq 'smaller'){$taskQuality+=4}
    $taskPreset=if($taskCodec -eq 'libx264'){'fast'}else{'p5'};$taskQualityMode=if($taskCodec -eq 'libx264'){'crf'}else{'cq'}
    $taskMuxer=if($Profile.container -eq 'mp4'){'mp4'}else{'matroska'}
    if($Diagnostic.status -ne 'success' -or $Diagnostic.range[0] -ne $Profile.start -or $Diagnostic.range[1] -ne $Profile.end){throw 'Export did not successfully validate the expected range'}
    if([string]::IsNullOrWhiteSpace($Diagnostic.taskId)){throw 'Missing export task ID'}
    [void][guid]$Diagnostic.taskId
    foreach($taskContext in @($Diagnostic.parentContext,$Diagnostic.workerStartContext,$Diagnostic.workerFirstFrameContext,$Diagnostic.workerEncodedContext)){
        if($null -eq $taskContext -or $taskContext.session -ne $taskSession -or $taskContext.pid -le 0){throw 'Missing or mismatched actual export process session evidence'}
    }
    foreach($taskSettings in @($Diagnostic.settings,$Diagnostic.workerConfiguration)){
        if($taskSettings.vcodec -ne $taskCodec -or $taskSettings.qualityLevel -ne $taskLevel -or $taskSettings.quality -ne $taskQuality -or $taskSettings.qualityMode -ne $taskQualityMode -or $taskSettings.preset -ne $taskPreset){throw 'Product quality differs from actual worker configuration'}
        if($taskSettings.container -ne $Profile.container -or $taskSettings.muxer -ne $taskMuxer -or ($Profile.container -eq 'mp4' -and $taskSettings.muxFlags -ne '+faststart')){throw 'Container/muxer/faststart configuration mismatch'}
        if($taskSettings.consumerThreads -ne 2 -or $taskSettings.decoderThreads -ne 2 -or $taskSettings.real_time -ne -2){throw 'Unrelated scheduling setting changed'}
    }
    if($Diagnostic.settings.requestedQuality -ne $taskLevel -or $Diagnostic.settings.configurationSource -ne 'product-quality' -or $null -ne $Diagnostic.settings.requestedH264Threads -or $null -ne $Diagnostic.settings.requestedNvencSettings){throw 'Expected explicit product-quality path without experimental overrides'}
    foreach($taskSettings in @($Diagnostic.settings,$Diagnostic.workerConfiguration)){
        if($taskSettings.acodec -ne 'aac' -or $taskSettings.audioBitrate -ne 320000 -or $taskSettings.sampleRate -ne 48000 -or $taskSettings.channels -ne 2){throw 'Expected production AAC320kbps48kHz stereo'}
    }
    if($Diagnostic.workerExit.code -ne 0 -or $Diagnostic.workerExit.crashed){throw 'Export worker did not exit successfully'}
    $taskEvidence=$Diagnostic.encoderEvidence
    if($taskCodec -eq 'libx264'){
        if($Diagnostic.settings.videoEncoderThreads -ne 8 -or $taskEvidence.available -ne $true -or $taskEvidence.threads -ne 8 -or $taskEvidence.crf -ne $taskQuality){throw 'Actual x264 SEI does not confirm CRF/threads'}
    }else{
        $taskActual=$taskEvidence.encoderOptionsAtClose
        if($taskEvidence.available -ne $true -or $taskEvidence.codec -ne 'h264_nvenc' -or $taskEvidence.codecOpenAtClose -ne $true -or $taskEvidence.acceptedSendCallsAtClose -lt $taskFrames -or $taskActual.cq -ne $taskQuality -or $taskActual.presetName -ne 'p5' -or $taskActual.rcName -ne 'vbr' -or $taskActual.tuneName -ne 'hq' -or $taskActual.multipassName -ne 'disabled'){throw 'Actual initialized NVENC context does not confirm the product quality'}
    }
    $taskLayout=$Diagnostic.containerEvidence
    if($taskLayout.available -ne $true -or $taskLayout.container -ne $Profile.container -or $taskLayout.formatName -ne $taskMuxer){throw 'Actual container layout evidence missing or mismatched'}
    if($Profile.container -eq 'mp4'){
        if($taskLayout.faststart -ne $true -or $taskLayout.fragmented -ne $false -or $taskLayout.moovOffset -ge $taskLayout.mdatOffset){throw 'MP4 is not a standard faststart file'}
        if($null -eq $Diagnostic.outputTimingEvidence -or $Diagnostic.outputTimingEvidence.available -ne $true){throw 'Actual bounded MP4 presentation/AAC timing evidence missing'}
        $taskTiming=$Diagnostic.outputTimingEvidence
        foreach($taskField in @('expectedDurationSeconds','videoStartSeconds','videoDurationSeconds','videoToleranceSeconds','audioFirstPacket','audioLastPacket','audioFirstSkipSamples','audioLastDiscardPaddingSamples','audioPresentationStartSeconds','audioPacketEndMinusExpectedSamples')){
            if($null -eq $taskTiming.PSObject.Properties[$taskField]){throw "Missing MP4 timing field: $taskField"}
        }
        if([Math]::Abs($taskTiming.expectedDurationSeconds-$taskFrames/30.) -gt 0.000001 -or [Math]::Abs($taskTiming.videoStartSeconds) -gt $taskTiming.videoToleranceSeconds -or [Math]::Abs($taskTiming.videoDurationSeconds-$taskFrames/30.) -gt $taskTiming.videoToleranceSeconds -or $taskTiming.headPacketCount -lt 1 -or $taskTiming.headPacketCount -gt 64 -or $taskTiming.tailPacketCount -lt 1 -or $taskTiming.tailPacketCount -gt 2048 -or $null -eq $taskTiming.audioFirstPacket.pts_time -or $null -eq $taskTiming.audioLastPacket.pts_time){throw 'MP4 timing/window/range evidence mismatch'}
    }
    $taskVideo=@($Diagnostic.outputProbe.streams | Where-Object {$_.codec_type -eq 'video'});$taskAudio=@($Diagnostic.outputProbe.streams | Where-Object {$_.codec_type -eq 'audio'})
    if($taskVideo.Count -ne 1 -or $taskAudio.Count -ne 1 -or $taskVideo[0].nb_read_frames -ne "$taskFrames" -or $taskVideo[0].codec_name -ne 'h264' -or $taskVideo[0].width -ne 1920 -or $taskVideo[0].height -ne 1080 -or $taskVideo[0].avg_frame_rate -ne '30/1' -or $taskVideo[0].pix_fmt -ne 'yuv420p' -or $taskVideo[0].color_space -ne 'bt709' -or $taskVideo[0].color_transfer -ne 'bt709' -or $taskVideo[0].color_primaries -ne 'bt709' -or $taskAudio[0].codec_name -ne 'aac' -or $taskAudio[0].sample_rate -ne '48000' -or $taskAudio[0].channels -ne 2){throw 'Output complete frame count or fixed video/audio specification mismatch'}
    foreach($taskName in @('encode','frame_count','decode_check','commit','cleanup')){
        $taskPhase=@($Diagnostic.phases | Where-Object {$_.name -eq $taskName})
        if($taskPhase.Count -ne 1 -or $taskPhase[0].elapsedMs -lt 0 -or $taskPhase[0].result -ne 'complete'){throw "Missing successful $taskName phase"}
    }
    $taskSum=($Diagnostic.phases | Measure-Object -Property elapsedMs -Sum).Sum
    if($Diagnostic.totalMs -ne $taskSum -or $Diagnostic.phaseSumMs -ne $taskSum -or $Diagnostic.outputBytes -le 0 -or $Diagnostic.outputBytes -ne (Get-Item -LiteralPath $Media).Length){throw 'Stage sum or output byte count mismatch'}
}
function Assert-AcceptanceComparison($Report,$Profile,[switch]$Full) {
    $taskLength=$Profile.end-$Profile.start;$taskPoints=@($Report.frames | ForEach-Object {$_.projectFrame})
    foreach($taskField in @('frames','pictureTolerancePassed','worstRgbRmse','audioCompared','audioComparisonPassed','audioComparisonShiftSamples','audioLagIdentifiable','audioSlices','comparisonMode')){
        if($null -eq $Report.PSObject.Properties[$taskField]){throw "Missing comparison field: $taskField"}
    }
    if(@($taskPoints | Where-Object {$_ -lt $Profile.start -or $_ -ge $Profile.end}).Count){throw 'Picture outside requested range'}
    if($Report.pictureTolerancePassed -ne $true -or $Report.worstRgbRmse -lt 0 -or $Report.worstRgbRmse -ge $taskPlan.criteria.maxWorstRgbRmseExclusive -or $taskPoints -notcontains $Profile.start -or $taskPoints -notcontains ($Profile.end-1)){throw 'Picture error or range endpoints failed'}
    foreach($taskAt in @(239,240,269,270)){if($taskAt -ge $Profile.start -and $taskAt -lt $Profile.end -and $taskPoints -notcontains $taskAt){throw 'Missing exact gap boundary picture'}}
    if($Full -and $taskPoints.Count -ne $taskPlan.criteria.fullPicturePoints){throw 'Expected the fixed 29 distributed full-length pictures'}
    if($Report.audioCompared -ne $true -or $Report.audioComparisonPassed -ne $true -or $Report.audioComparisonPassed -notin @($true,$false) -or $Report.audioComparisonShiftSamples -ne 0 -or $Report.audioLagIdentifiable -ne $true){throw 'Missing valid original-position stereo PCM comparison'}
    $taskMode=if($Full){'distributed-pictures-and-sampled-pcm'}else{'pictures-and-strict-pcm'}
    $taskCount=if($Full){3}else{1}
    if($Report.comparisonMode -ne $taskMode -or @($Report.audioSlices).Count -ne $taskCount){throw 'Wrong audio sampling mode/count'}
    $taskStarts=if($Full){@(0,([int][Math]::Floor($taskLength/2)-30),($taskLength-60))}else{@(0)}
    for($taskIndex=0;$taskIndex -lt $taskCount;++$taskIndex){
        $taskSlice=@($Report.audioSlices)[$taskIndex];$taskFrames=if($Full){60}else{$taskLength}
        foreach($taskField in @('firstOutputFrame','firstProjectFrame','frames','referenceSamples','decodedSamples','extraDecodedSamples','passed','comparisonShiftSamples','lagIdentifiable','audioLagSamples','windows')){
            if($null -eq $taskSlice.PSObject.Properties[$taskField]){throw "Missing PCM slice field: $taskField"}
        }
        if($taskSlice.firstOutputFrame -ne $taskStarts[$taskIndex] -or $taskSlice.firstProjectFrame -ne ($Profile.start+$taskStarts[$taskIndex]) -or $taskSlice.frames -ne $taskFrames -or $taskSlice.referenceSamples -ne $taskFrames*1600 -or $taskSlice.extraDecodedSamples -lt 0 -or $taskSlice.extraDecodedSamples -gt 2048 -or $taskSlice.decodedSamples -ne ($taskSlice.referenceSamples+$taskSlice.extraDecodedSamples)){throw 'PCM sample count, range mapping or trailing sample evidence mismatch'}
        if($taskSlice.passed -ne $true -or $taskSlice.passed -notin @($true,$false) -or $taskSlice.comparisonShiftSamples -ne 0 -or ($taskSlice.lagIdentifiable -eq $true -and $taskSlice.audioLagSamples -ne 0) -or ($taskSlice.lagIdentifiable -eq $false -and $null -ne $taskSlice.audioLagSamples)){throw 'Nonzero identifiable audio lag or shifted comparison'}
        if(@($taskSlice.windows).Count -lt 6 -or @($taskSlice.windows | Where-Object {$_.channel -eq 0}).Count -eq 0 -or @($taskSlice.windows | Where-Object {$_.channel -eq 1}).Count -eq 0){throw 'Missing stereo PCM windows'}
        foreach($taskChannel in @(0,1)){
            $taskHead=@($taskSlice.windows | Where-Object {$_.channel -eq $taskChannel -and $_.centerSample -eq 0})
            $taskTail=@($taskSlice.windows | Where-Object {$_.channel -eq $taskChannel -and $_.centerSample -eq ($taskSlice.referenceSamples-1)})
            if($taskHead.Count -ne 1 -or $taskHead[0].samples -ne 6000 -or $taskTail.Count -ne 1 -or $taskTail[0].samples -ne 6001){throw 'Missing exact stereo head6000 or tail6001 windows'}
        }
        foreach($taskWindow in $taskSlice.windows){
            foreach($taskField in @('passed','samples','channel','centerSample','referencePower','zeroOffsetNormalizedRmse','zeroOffsetAbsoluteRmse')){
                if($null -eq $taskWindow.PSObject.Properties[$taskField]){throw "Missing PCM window field: $taskField"}
            }
            if($taskWindow.channel -notin @(0,1) -or $taskWindow.zeroOffsetNormalizedRmse -lt 0 -or $taskWindow.zeroOffsetAbsoluteRmse -lt 0){throw 'Invalid PCM window metric'}
            if($taskWindow.passed -notin @($true,$false) -or $taskWindow.samples -le 0 -or ($taskWindow.referencePower -lt 1e-12 -and $taskWindow.zeroOffsetAbsoluteRmse -ge $taskPlan.criteria.maxSilentAbsoluteRmseExclusive)){throw 'Invalid or non-silent PCM window'}
            if($taskWindow.passed -ne $true -or $taskWindow.zeroOffsetNormalizedRmse -ge $taskPlan.criteria.maxPcmNormalizedExclusive){throw 'Original-position PCM window exceeded tolerance'}
        }
    }
}
function Invoke-AcceptanceTrial($Profile,[switch]$Full) {
    Assert-ComparisonSnapshot
    $taskName=$Profile.name;$taskProject=if($Profile.project -eq 'full'){$taskConfig.fullProject.path}else{$taskConfig.mixedProject.path}
    $taskMedia="$taskExperiment\$taskName.$($Profile.container)";$taskResult="$taskExperiment\$taskName-result.json";$taskCompare="$taskExperiment\$taskName-comparison.json"
    if((Test-Path -LiteralPath $taskMedia) -or (Test-Path -LiteralPath $taskResult) -or @($taskTrials | Where-Object {$_.name -eq $taskName}).Count){throw 'Trial already attempted; no overwrite or duplicate full export'}
    $taskBudget=if($Full){6300}else{300}
    $taskTrial=[ordered]@{name=$taskName;full=[bool]$Full;codec=$Profile.codec;container=$Profile.container;range=@($Profile.start,$Profile.end);status='failed';dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;taskId=$null;error=$null;project=$taskProject;output=$taskMedia;runnerResult=$taskResult}
    try {
        Invoke-ComparisonProcess $taskName "$taskBuildDir\export-benchmark.exe" @('run',$taskProject,$taskMedia,$taskResult,[string]$taskBudget,'--codec',$Profile.codec,'--quality','current','--container',$Profile.container,'--start',[string]$Profile.start,'--end',[string]$Profile.end) ($taskBudget+30) -Measure
        $taskRunner=[IO.File]::ReadAllText($taskResult) | ConvertFrom-Json
        $taskDiagnostic=[IO.File]::ReadAllText($taskRunner.diagnostic) | ConvertFrom-Json
        $taskTrial.taskId=$taskDiagnostic.taskId;$taskTrial.diagnostic=Get-AcceptanceFile $taskRunner.diagnostic
        if($taskRunner.harnessTimeout -or $taskRunner.error -or $taskRunner.diagnosticWarning){throw 'Export runner reported failure/warning'}
        Assert-AcceptanceDiagnostic $taskDiagnostic $Profile $taskMedia
        foreach($taskField in @('settings','workerConfiguration','encoderEvidence','containerEvidence','outputTimingEvidence','outputProbe','totalMs','phaseSumMs','phases','outputBytes','workerStartContext','workerFirstFrameContext','workerEncodedContext')){$taskTrial[$taskField]=$taskDiagnostic.$taskField}
        $taskTrial.outputModifiedUtc=(Get-Item -LiteralPath $taskMedia).LastWriteTimeUtc.ToString('o')
        $taskArgs=@($taskProject,$taskMedia,[string]$Profile.start,[string]$Profile.end,$taskCompare,'--frames-dir',"$taskExperiment\$taskName-frames",'--audio-evidence-dir',"$taskExperiment\$taskName-pcm")
        $taskCompareBudget=240;if($Full){$taskArgs+=@('--sparse-pictures','--sample-audio');$taskCompareBudget=480}else{$taskArgs+='--strict-audio'}
        Invoke-ComparisonProcess ($taskName+'-compare') "$taskBuildDir\verify-export.exe" $taskArgs $taskCompareBudget
        $taskReport=[IO.File]::ReadAllText($taskCompare) | ConvertFrom-Json
        $taskTrial.comparison=Get-AcceptanceFile $taskCompare;$taskTrial.quality=$taskReport
        Assert-AcceptanceComparison $taskReport $Profile -Full:$Full
        Assert-ReferencePcm $taskReport $Profile -Full:$Full
        $taskTrial.audioPayload=Get-AudioPayload ($taskName+'-audio-payload') $taskMedia
        $taskTrial.status='success'
    } catch {$taskTrial.error=$_.Exception.Message}
    finally {
        try {
            if(-not $taskTrial.taskId -and (Test-Path -LiteralPath $taskResult)){$taskRunner=[IO.File]::ReadAllText($taskResult) | ConvertFrom-Json;$taskTrial.diagnostic=Get-AcceptanceFile $taskRunner.diagnostic;$taskTrial.taskId=([IO.File]::ReadAllText($taskRunner.diagnostic) | ConvertFrom-Json).taskId}
            if(Test-Path -LiteralPath $taskCompare){$taskTrial.comparison=Get-AcceptanceFile $taskCompare;$taskTrial.quality=[IO.File]::ReadAllText($taskCompare) | ConvertFrom-Json}
            $taskTrial.pcmEvidence=@();foreach($taskSlice in @($taskTrial.quality.audioSlices)){foreach($taskPath in @($taskSlice.referencePcmPath,$taskSlice.actualPcmPath)){if($taskPath){$taskTrial.pcmEvidence+=Get-AcceptanceFile $taskPath}}}
            $taskTrial.load=Join-Path $taskLogDir "$taskName\load.json"
            if(Test-Path -LiteralPath $taskTrial.load){$taskLoads=@([IO.File]::ReadAllText($taskTrial.load) | ConvertFrom-Json);$taskTrial.systemCpuPercent=Get-ComparisonStats @($taskLoads | ForEach-Object {$_.systemCpuPercent})}
        } catch {$taskTrial.evidenceError=$_.Exception.Message;$taskTrial.status='failed'}
        $script:taskTrials+=[pscustomobject]$taskTrial;Save-AcceptanceSummary
    }
}
function Assert-AcceptanceFullGate {
    if(Test-Path -LiteralPath "$taskExperiment\full-approval.json"){throw 'The full attempt has already been authorized; no repeat after interruption'}
    Assert-ComparisonSnapshot
    foreach($taskProfile in $taskPlan.profiles){
        $taskFound=@($taskTrials | Where-Object {$_.name -eq $taskProfile.name})
        if($taskFound.Count -ne 1 -or $taskFound[0].status -ne 'success'){throw 'All five short trials must pass before Full'}
        $taskTrial=$taskFound[0];[void](Assert-AcceptanceFile $taskTrial.diagnostic);[void](Assert-AcceptanceFile $taskTrial.comparison)
        if((Get-Item -LiteralPath $taskTrial.output).LastWriteTimeUtc.ToString('o') -ne $taskTrial.outputModifiedUtc){throw 'Short output changed after comparison'}
        Assert-AcceptanceDiagnostic ([IO.File]::ReadAllText($taskTrial.diagnostic.path) | ConvertFrom-Json) $taskProfile $taskTrial.output
        $taskReport=[IO.File]::ReadAllText($taskTrial.comparison.path) | ConvertFrom-Json
        Assert-AcceptanceComparison $taskReport $taskProfile;Assert-ReferencePcm $taskReport $taskProfile
        foreach($taskPcm in $taskTrial.pcmEvidence){[void](Assert-AcceptanceFile $taskPcm)}
    }
    [void](Assert-AcceptanceFile $taskConfig.shortReviewEvidence)
    $taskReview=[IO.File]::ReadAllText($taskConfig.shortReviewEvidence.path) | ConvertFrom-Json
    if($taskReview.approved -ne $true -or @($taskReview.taskIds).Count -ne 5){throw 'Explicit hash-bound review of all five short trials is required'}
    [void](Assert-AcceptanceFile $taskReview.summary)
    if([IO.Path]::GetFullPath($taskReview.summary.path) -ne [IO.Path]::GetFullPath("$taskExperiment\summary.json")){throw 'Review belongs to a different experiment'}
    foreach($taskTrial in $taskTrials){if($taskTrial.taskId -notin @($taskReview.taskIds)){throw 'Review omitted or substituted a short task'}}
    Save-ComparisonJson "$taskExperiment\full-approval.json" ([pscustomobject]@{review=$taskConfig.shortReviewEvidence;shortSummary=$taskReview.summary;taskIds=$taskReview.taskIds;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID})
}
try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1';$env:FRAMERAI_AAC_TAP_DIRECTORY=$null;$env:FRAMERAI_AAC_TAP_SAMPLES=$null
    if($taskConfig.schemaVersion -ne 1){throw 'Expected acceptance schema1'}
    foreach($taskKey in @('mixedProject','fullProject','baselineShortDiagnostic','baselineFullDiagnostic','baselineShortComparison','baselineFullComparison','baselineSummary','candidateAudit','deploymentEvidence')){$taskBoundFiles+=Assert-AcceptanceFile $taskConfig.$taskKey}
    $taskCandidate=[IO.File]::ReadAllText($taskConfig.candidateAudit.path) | ConvertFrom-Json
    if($taskCandidate.candidateBitrate -ne 320000 -or $taskCandidate.headsPassed -ne $true -or @($taskCandidate.cases).Count -ne 2 -or @($taskCandidate.cases | Where-Object {$_.headPassed -ne $true -or $_.comparisonShiftSamples -ne 0 -or $_.audioLagSamples -ne 0}).Count){throw 'Approved320kbps diagnostic candidate required'}
    $taskDeployment=[IO.File]::ReadAllText($taskConfig.deploymentEvidence.path) | ConvertFrom-Json
    if(@($taskDeployment.sourceFiles).Count -lt 1 -or @($taskDeployment.products).Count -lt 2 -or -not $taskDeployment.plugin){throw 'Expected source/product/production-plugin deployment bindings'}
    foreach($taskSourceFile in $taskDeployment.sourceFiles){$taskBoundFiles+=Assert-AcceptanceFile $taskSourceFile}
    foreach($taskProduct in $taskDeployment.products){
        $taskBoundFiles+=Assert-AcceptanceFile $taskProduct.built;$taskBoundFiles+=Assert-AcceptanceFile $taskProduct.deployed
        if($taskProduct.built.sha256 -ne $taskProduct.deployed.sha256){throw 'Built/deployed product hash mismatch'}
    }
    foreach($taskExe in @("$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe")){
        if(@($taskDeployment.products | Where-Object {[IO.Path]::GetFullPath($_.deployed.path) -eq [IO.Path]::GetFullPath($taskExe)}).Count -ne 1){throw 'Deployment does not bind an acceptance executable'}
    }
    $taskBoundFiles+=Assert-AcceptanceFile $taskDeployment.plugin
    if([IO.Path]::GetFullPath($taskDeployment.plugin.path) -ne [IO.Path]::GetFullPath("$MltPrefix\lib\mlt\mltavformat.dll")){throw 'Deployment plugin path differs from the active MLT repository'}
    $taskOriginalShort=[IO.File]::ReadAllText($taskConfig.baselineShortComparison.path) | ConvertFrom-Json
    $taskOriginalFull=[IO.File]::ReadAllText($taskConfig.baselineFullComparison.path) | ConvertFrom-Json
    $taskHistorical=[IO.File]::ReadAllText($taskConfig.baselineSummary.path) | ConvertFrom-Json
    foreach($taskPair in @(@('baselineShortComparison',$taskOriginalShort),@('baselineFullComparison',$taskOriginalFull))){
        $taskKey=$taskPair[0];$taskReport=$taskPair[1]
        $taskOldTrial=@($taskHistorical.trials | Where-Object {[IO.Path]::GetFullPath($_.comparison) -eq [IO.Path]::GetFullPath($taskConfig.$taskKey.path)})
        if($taskOldTrial.Count -ne 1 -or $taskOldTrial[0].comparisonSha256 -ne $taskConfig.$taskKey.sha256){throw 'Historical comparison binding mismatch'}
        foreach($taskSlice in $taskReport.audioSlices){
            $taskOriginalFile=@($taskOldTrial[0].pcmEvidence | Where-Object {[IO.Path]::GetFullPath($_.path) -eq [IO.Path]::GetFullPath($taskSlice.referencePcmPath)})
            if($taskOriginalFile.Count -ne 1){throw 'Original reference SHA256 missing from the historical summary'}
            $taskBoundFiles+=Assert-AcceptanceFile $taskOriginalFile[0]
        }
    }
    foreach($taskPair in @(@('mixed31',$taskOriginalShort),@('fullHead',$taskOriginalFull))){
        $taskOriginalCase=@($taskCandidate.cases | Where-Object {$_.name -eq $taskPair[0]})
        if($taskOriginalCase.Count -ne 1 -or [IO.Path]::GetFullPath($taskOriginalCase[0].referencePcm.path) -ne [IO.Path]::GetFullPath($taskPair[1].audioSlices[0].referencePcmPath)){throw 'Candidate original reference mismatch'}
        $taskBoundFiles+=Assert-AcceptanceFile $taskOriginalCase[0].referencePcm
    }
    foreach($taskKey in @('baselineShortDiagnostic','baselineFullDiagnostic')){
        $taskBase=[IO.File]::ReadAllText($taskConfig.$taskKey.path) | ConvertFrom-Json;$taskSources+=@($taskBase.sources)
        $taskExpectedFrames=if($taskKey -eq 'baselineShortDiagnostic'){930}else{30358}
        if($taskBase.status -ne 'success' -or $taskBase.range[0] -ne 0 -or $taskBase.range[1] -ne $taskExpectedFrames -or $taskBase.settings.audioBitrate -ne 192000 -or $taskBase.settings.acodec -ne 'aac' -or $taskBase.settings.sampleRate -ne 48000 -or $taskBase.settings.channels -ne 2){throw 'Original diagnostic status/range/AAC192 baseline mismatch'}
        $taskItem=Get-Item -LiteralPath $taskBase.target
        if($taskItem.Length -ne $taskBase.outputBytes){throw 'Original output byte count changed'}
        $taskBaselineMedia+=[pscustomobject]@{name=$taskKey;path=$taskBase.target;bytes=$taskItem.Length;modifiedUtc=$taskItem.LastWriteTimeUtc.ToString('o')}
    }
    if($Mode -eq 'Short'){
        if(Test-Path -LiteralPath $taskExperiment){throw 'Short requires a fresh acceptance directory'}
        New-Item -ItemType Directory -Path $taskExperiment | Out-Null
        Save-ComparisonJson "$taskExperiment\snapshot.json" (Get-ComparisonSnapshot)
        Save-ComparisonJson "$taskExperiment\plan.json" $taskPlan
        Save-ComparisonJson "$taskExperiment\configuration-short.json" $taskConfig
    }else{
        Assert-ComparisonSnapshot
        $taskSavedSummary=[IO.File]::ReadAllText("$taskExperiment\summary.json") | ConvertFrom-Json
        $taskTrials=@($taskSavedSummary.trials);$taskProcesses=@($taskSavedSummary.processes)
        if(@($taskTrials | Where-Object {$_.full}).Count){throw 'The one full trial has already been attempted'}
        Assert-AcceptanceFullGate
        Save-ComparisonJson "$taskExperiment\configuration-full.json" $taskConfig
    }
    New-Item -ItemType Directory -Path $taskLogDir | Out-Null
    if($Mode -eq 'Short'){
        $taskBaseline=Get-AudioPayload 'baseline-short-audio-payload' (@($taskBaselineMedia | Where-Object {$_.name -eq 'baselineShortDiagnostic'})[0].path)
        Save-ComparisonJson "$taskExperiment\baseline-short-payload.json" $taskBaseline
        foreach($taskProfile in $taskPlan.profiles){if($taskCleanupUnsafe){throw 'Unsafe cleanup blocks further trials'};Invoke-AcceptanceTrial $taskProfile}
        if(@($taskTrials | Where-Object {$_.status -ne 'success'}).Count){throw 'Short acceptance failed; all attempted evidence retained'}
    }else{
        $taskBaseline=Get-AudioPayload 'baseline-full-audio-payload' (@($taskBaselineMedia | Where-Object {$_.name -eq 'baselineFullDiagnostic'})[0].path)
        Save-ComparisonJson "$taskExperiment\baseline-full-payload.json" $taskBaseline
        $taskFull=[pscustomobject]@{name='full-gap-libx264-current-mp4';project='full';codec='libx264';qualityLevel='current';container='mp4';start=0;end=30358}
        Invoke-AcceptanceTrial $taskFull -Full
        if(@($taskTrials | Where-Object {$_.full -and $_.status -ne 'success'}).Count){throw 'Full acceptance failed; original gates and artifact retained'}
    }
    Assert-ComparisonSnapshot
    Write-Host "AAC320 $Mode completed: $taskExperiment"
} finally {
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    $env:FRAMERAI_AAC_TAP_DIRECTORY=$taskSavedTapDirectory;$env:FRAMERAI_AAC_TAP_SAMPLES=$taskSavedTapSamples
}
