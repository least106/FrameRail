param(
    [ValidateSet('Prepare','Short','Full','FullSupplement','Playback','Diagnose')][string]$Mode='Prepare',
    [string]$BuildDirectory='.deps/build/session',
    [string]$Configuration='.deps/mp4-export-config.json',
    [string]$OutputDirectory=('.deps/logs/mp4-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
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
$taskPlayer=if($taskConfig.player){[IO.Path]::GetFullPath([string]$taskConfig.player)}else{$null}
Add-Type -TypeDefinition '
using System;
using System.Runtime.InteropServices;
public static class Mp4ExportLoad {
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

function Get-Mp4Plan {
    $taskProfiles=@()
    foreach($taskCodec in $taskCodecs){
        foreach($taskLevel in $taskLevels){
            $taskStart=if($taskLevel -eq 'balanced'){90}else{0};$taskEnd=if($taskLevel -eq 'balanced'){840}else{930}
            $taskProfiles += [pscustomobject]@{name="short-$taskCodec-$taskLevel-mp4";codec=$taskCodec;qualityLevel=$taskLevel;container='mp4';start=$taskStart;end=$taskEnd}
        }
        $taskProfiles += [pscustomobject]@{name="short-$taskCodec-balanced-mkv";codec=$taskCodec;qualityLevel='balanced';container='mkv';start=90;end=840}
    }
    [pscustomobject]@{schemaVersion=1;experiment='h264-mp4';profiles=$taskProfiles;motionSourceStartFrame=9000;shortSourceFrames=900;shortProjectFrames=930;fullProjectFrames=30358;
        source='Same source300..330sec reviewed previously; linked one-second gap at project240..270, zoom120..360, external music75..525 with gain0.25 and volume effect180..450. Full uses existing source0..end gap reconstruction only.';
        criteria=[pscustomobject]@{maxWorstRgbRmseExclusive=8;maxPcmNormalizedExclusive=0.12;maxSilentAbsoluteRmseExclusive=0.00001;audioLagSamples=0;audioShiftSamples=0;fullPicturePoints=29};
        fixed='Product quality paths only: software CRF18/20/22 fast threads8; NVENC CQ20/22/24 p5 VBR HQ multipass disabled. 1080p30 SDR BT709 yuv420p, AAC192k48k stereo, shared/decoder threads2 real_time=-2. No quality/size/speed recalibration.';
        sampling='Short: every30frames, cuts/effects/endpoints/thirds plus zero-offset stereo PCM. Full:29 bounded distributed picture points and head/middle/tail2sec zero-offset PCM. Lag search is diagnostic only; identifiable nonzero lag fails. Native AAC skip/edit metadata may be honored by decoder; samples are never manually shifted.';
        container='MP4 standard nonfragmented faststart, actual moov before mdat; bounded actual encoder evidence and head/tail packet timestamps with AAC skip/padding. Legal negative DTS and reordered PTS are allowed by the engine. Same-codec balanced MKV controls use identical project/config/range and reference positions.';
        cache='Single output per profile, no warmup or cache flush, no scheduling/CPU Sets/affinity changes. Single stage times descriptive only.';
        budgets=[pscustomobject]@{prepareSeconds=60;shortExportSeconds=300;fullExportSeconds=6300;exportKillGraceSeconds=30;shortComparisonSeconds=240;fullComparisonSeconds=480;playbackSeconds=30};
        full='Normal Full still requires all eight raw gates to pass. FullSupplement is a separate, explicitly reviewed container-only continuation after all eight complete integrity/picture/zero-lag checks, retaining raw12% failures and matching-MKV PCM evidence. Both modes share one software/current full-gap MP4 output; no duplicate full export.';
        rawPcmFailure='The original normalized PCM RMSE<0.12 remains unchanged. Short completes all eight and returns failure if any trial fails. Supplemental container evidence is not a pass of the original raw PCM gate; no samples, windows, thresholds or audio settings are changed.';
        playback='ffplay public CLI, both balanced MP4 files, muted opening at0/middle/tail, tail toEOF. Records process status; not an automated slider drag or universal platform compatibility claim.'}
}
function Get-ComparisonSnapshot {
    $taskFiles=@();$taskSources=@()
    foreach($taskPath in @($taskConfig.source,$taskConfig.externalAudio)){
        $taskSource=Get-Item -LiteralPath $taskPath
        $taskSources += [pscustomobject]@{path=$taskSource.FullName;bytes=$taskSource.Length;modifiedUtc=$taskSource.LastWriteTimeUtc.ToString('o')}
    }
    $taskPaths=@("$taskBuildDir\export-benchmark.exe","$taskBuildDir\verify-export.exe","$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe","$env:LOCALCUT_FFMPEG_BIN\ffprobe.exe","$MltPrefix\lib\mlt\mltavformat.dll","$MltPrefix\bin\mlt-7.dll","$MltPrefix\bin\mlt++-7.dll","$PSScriptRoot\Test-Mp4Export.ps1","$PSScriptRoot\Test-Session.ps1","$PSScriptRoot\Enter-Dev.ps1","$PSScriptRoot\Invoke-IsolatedTests.ps1","$PSScriptRoot\Run-IsolatedTestJob.ps1","$taskExperiment\manifest.json","$taskExperiment\plan.json","$taskExperiment\mixed-short.json","$taskExperiment\full-gap.json")
    if($taskPlayer){$taskPaths += $taskPlayer}
    foreach($taskPath in $taskPaths){$taskFiles += [pscustomobject]@{path=[IO.Path]::GetFullPath($taskPath);sha256=(Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash}}
    [pscustomobject]@{schemaVersion=1;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;sources=$taskSources;files=$taskFiles}
}
function Assert-ComparisonSnapshot {
    [void](Assert-IsolatedTestSession)
    $taskSaved=[IO.File]::ReadAllText("$taskExperiment\snapshot.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    if((Get-ComparisonSnapshot | ConvertTo-Json -Depth 12 -Compress) -cne $taskSaved){throw 'Experiment identity/binary/script/project/source/player snapshot changed; use a new directory'}
    $taskSavedPlan=[IO.File]::ReadAllText("$taskExperiment\plan.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
    if(($taskPlan | ConvertTo-Json -Depth 12 -Compress) -cne $taskSavedPlan){throw 'Fixed MP4 plan changed; use a new directory'}
}
function Save-Mp4Summary {
    Save-ComparisonJson "$taskExperiment\mp4-summary.json" ([pscustomobject]@{schemaVersion=1;experiment='h264-mp4';plan="$taskExperiment\plan.json";snapshot="$taskExperiment\snapshot.json";
        account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;trials=@($script:taskTrials);
        measurement='No sample is discarded. Stage times exclude comparison and playback. CPU/GPU/encoder load is whole-machine and not proof of worker hardware use. Actual worker evidence and three CPU Sets captures retained. No speed/size benefit claim.'})
}
function Assert-Mp4Diagnostic($Diagnostic,$Profile,[string]$Media) {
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
function Assert-Mp4Comparison($Report,$Profile,[switch]$Full,[switch]$ContainerSupplement) {
    $taskLength=$Profile.end-$Profile.start;$taskPoints=@($Report.frames | ForEach-Object {$_.projectFrame})
    foreach($taskField in @('frames','pictureTolerancePassed','worstRgbRmse','audioCompared','audioComparisonPassed','audioComparisonShiftSamples','audioLagIdentifiable','audioSlices','comparisonMode')){
        if($null -eq $Report.PSObject.Properties[$taskField]){throw "Missing comparison field: $taskField"}
    }
    if(@($taskPoints | Where-Object {$_ -lt $Profile.start -or $_ -ge $Profile.end}).Count){throw 'Picture outside requested range'}
    if($Report.pictureTolerancePassed -ne $true -or $Report.worstRgbRmse -lt 0 -or $Report.worstRgbRmse -ge $taskPlan.criteria.maxWorstRgbRmseExclusive -or $taskPoints -notcontains $Profile.start -or $taskPoints -notcontains ($Profile.end-1)){throw 'Picture error or range endpoints failed'}
    foreach($taskAt in @(239,240,269,270)){if($taskAt -ge $Profile.start -and $taskAt -lt $Profile.end -and $taskPoints -notcontains $taskAt){throw 'Missing exact gap boundary picture'}}
    if($Full -and $taskPoints.Count -ne $taskPlan.criteria.fullPicturePoints){throw 'Expected the fixed 29 distributed full-length pictures'}
    if($Report.audioCompared -ne $true -or (-not $ContainerSupplement -and $Report.audioComparisonPassed -ne $true) -or $Report.audioComparisonPassed -notin @($true,$false) -or $Report.audioComparisonShiftSamples -ne 0 -or $Report.audioLagIdentifiable -ne $true){throw 'Missing valid original-position stereo PCM comparison'}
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
        if((-not $ContainerSupplement -and $taskSlice.passed -ne $true) -or $taskSlice.passed -notin @($true,$false) -or $taskSlice.comparisonShiftSamples -ne 0 -or ($taskSlice.lagIdentifiable -eq $true -and $taskSlice.audioLagSamples -ne 0) -or ($taskSlice.lagIdentifiable -eq $false -and $null -ne $taskSlice.audioLagSamples)){throw 'Nonzero identifiable audio lag or shifted comparison'}
        if(@($taskSlice.windows).Count -lt 6 -or @($taskSlice.windows | Where-Object {$_.channel -eq 0}).Count -eq 0 -or @($taskSlice.windows | Where-Object {$_.channel -eq 1}).Count -eq 0){throw 'Missing stereo PCM windows'}
        foreach($taskWindow in $taskSlice.windows){
            foreach($taskField in @('passed','samples','channel','centerSample','referencePower','zeroOffsetNormalizedRmse','zeroOffsetAbsoluteRmse')){
                if($null -eq $taskWindow.PSObject.Properties[$taskField]){throw "Missing PCM window field: $taskField"}
            }
            if($taskWindow.channel -notin @(0,1) -or $taskWindow.zeroOffsetNormalizedRmse -lt 0 -or $taskWindow.zeroOffsetAbsoluteRmse -lt 0){throw 'Invalid PCM window metric'}
            if($taskWindow.passed -notin @($true,$false) -or $taskWindow.samples -le 0 -or ($taskWindow.referencePower -lt 1e-12 -and $taskWindow.zeroOffsetAbsoluteRmse -ge $taskPlan.criteria.maxSilentAbsoluteRmseExclusive)){throw 'Invalid or non-silent PCM window'}
            if(-not $ContainerSupplement -and ($taskWindow.passed -ne $true -or $taskWindow.zeroOffsetNormalizedRmse -ge $taskPlan.criteria.maxPcmNormalizedExclusive)){throw 'Original-position PCM window exceeded tolerance'}
            if($ContainerSupplement -and $taskWindow.passed -ne ($taskWindow.zeroOffsetNormalizedRmse -lt $taskPlan.criteria.maxPcmNormalizedExclusive)){throw 'Raw PCM status does not match the unchanged threshold'}
        }
        if($ContainerSupplement -and $taskSlice.passed -ne (@($taskSlice.windows | Where-Object {$_.passed -ne $true}).Count -eq 0)){throw 'PCM slice status does not match its raw windows'}
    }
    if($ContainerSupplement -and $Report.audioComparisonPassed -ne (@($Report.audioSlices | Where-Object {$_.passed -ne $true}).Count -eq 0)){throw 'PCM report status does not match its raw slices'}
}
function Invoke-Mp4Trial($Profile,[switch]$Full,[switch]$Supplement) {
    Assert-ComparisonSnapshot
    $taskName=$Profile.name;$taskMedia="$taskExperiment\$taskName.$($Profile.container)";$taskResult="$taskExperiment\$taskName-result.json";$taskComparison="$taskExperiment\$taskName-comparison.json"
    $taskProject=if($Full){"$taskExperiment\full-gap.json"}else{"$taskExperiment\mixed-short.json"}
    if((Test-Path -LiteralPath $taskMedia) -or (Test-Path -LiteralPath $taskResult) -or @($script:taskTrials | Where-Object {$_.name -eq $taskName}).Count){throw "Trial already exists: $taskName"}
    $taskBudget=if($Full){$taskPlan.budgets.fullExportSeconds}else{$taskPlan.budgets.shortExportSeconds}
    $taskTrial=[ordered]@{name=$taskName;full=[bool]$Full;containerSupplement=[bool]$Supplement;codec=$Profile.codec;qualityLevel=$Profile.qualityLevel;container=$Profile.container;range=@($Profile.start,$Profile.end);expectedFrames=($Profile.end-$Profile.start);status='running';project=$taskProject;
        projectSha256=(Get-FileHash -LiteralPath $taskProject -Algorithm SHA256).Hash;dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;output=$taskMedia;runnerResult=$taskResult;logs=(Join-Path $taskLogDir $taskName);taskId=$null;error=$null}
    try {
        Invoke-ComparisonProcess $taskName "$taskBuildDir\export-benchmark.exe" @('run',$taskProject,$taskMedia,$taskResult,"$taskBudget",'--codec',$Profile.codec,'--quality',$Profile.qualityLevel,'--container',$Profile.container,'--start',"$($Profile.start)",'--end',"$($Profile.end)") ($taskBudget+$taskPlan.budgets.exportKillGraceSeconds) -Measure
        $taskRunner=[IO.File]::ReadAllText($taskResult) | ConvertFrom-Json
        $taskDiagnostic=[IO.File]::ReadAllText($taskRunner.diagnostic) | ConvertFrom-Json
        $taskTrial.diagnostic=$taskRunner.diagnostic;$taskTrial.taskId=$taskDiagnostic.taskId;$taskTrial.diagnosticSha256=(Get-FileHash -LiteralPath $taskRunner.diagnostic -Algorithm SHA256).Hash
        Assert-Mp4Diagnostic $taskDiagnostic $Profile $taskMedia
        foreach($taskField in @('totalMs','phaseSumMs','phases','outputBytes','settings','workerConfiguration','encoderEvidence','containerEvidence','outputTimingEvidence','outputProbe','workerStartContext','workerFirstFrameContext','workerEncodedContext')){$taskTrial[$taskField]=$taskDiagnostic.$taskField}
        $taskTrial.outputModifiedUtc=(Get-Item -LiteralPath $taskMedia).LastWriteTimeUtc.ToString('o')
        $taskTrial.framesDirectory="$taskExperiment\$taskName-frames"
        $taskTrial.audioEvidenceDirectory="$taskExperiment\$taskName-pcm"
        $taskCompareArgs=@($taskProject,$taskMedia,"$($Profile.start)","$($Profile.end)",$taskComparison,'--frames-dir',$taskTrial.framesDirectory,'--audio-evidence-dir',$taskTrial.audioEvidenceDirectory)
        $taskCompareBudget=$taskPlan.budgets.shortComparisonSeconds
        if($Full){$taskCompareArgs+=@('--sparse-pictures','--sample-audio');$taskCompareBudget=$taskPlan.budgets.fullComparisonSeconds}else{$taskCompareArgs+='--strict-audio'}
        Invoke-ComparisonProcess "$taskName-compare" "$taskBuildDir\verify-export.exe" $taskCompareArgs $taskCompareBudget
        $taskTrial.comparison=$taskComparison;$taskTrial.quality=[IO.File]::ReadAllText($taskComparison) | ConvertFrom-Json
        $taskTrial.comparisonSha256=(Get-FileHash -LiteralPath $taskComparison -Algorithm SHA256).Hash
        Assert-Mp4Comparison $taskTrial.quality $Profile -Full:$Full
        $taskTrial.status='success'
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
            if(Test-Path -LiteralPath $taskComparison){$taskTrial.comparison=$taskComparison;$taskTrial.quality=[IO.File]::ReadAllText($taskComparison) | ConvertFrom-Json;$taskTrial.comparisonSha256=(Get-FileHash -LiteralPath $taskComparison -Algorithm SHA256).Hash}
        } catch {$taskTrial.diagnosticReadError=$_.Exception.Message}
        throw
    } finally {
        $taskTrial.comparisonProcess=@($script:taskProcesses | Where-Object {$_.name -eq "$taskName-compare"}) | Select-Object -Last 1
        $taskTrial.pcmEvidence=@()
        try {
            foreach($taskSlice in @($taskTrial.quality.audioSlices)){foreach($taskPcmPath in @($taskSlice.referencePcmPath,$taskSlice.actualPcmPath)){
                if($taskPcmPath -and (Test-Path -LiteralPath $taskPcmPath)){$taskTrial.pcmEvidence += [pscustomobject]@{path=$taskPcmPath;bytes=(Get-Item -LiteralPath $taskPcmPath).Length;sha256=(Get-FileHash -LiteralPath $taskPcmPath -Algorithm SHA256).Hash}}
            }}
        } catch {$taskTrial.pcmEvidenceError=$_.Exception.Message}
        $taskTrial.load=Join-Path $taskTrial.logs 'load.json'
        if(Test-Path -LiteralPath $taskTrial.load){
            try {$taskLoads=@([IO.File]::ReadAllText($taskTrial.load) | ConvertFrom-Json);$taskTrial.systemCpuPercent=Get-ComparisonStats @($taskLoads | Where-Object {$null -ne $_.systemCpuPercent} | ForEach-Object {$_.systemCpuPercent})}
            catch {$taskTrial.loadReadError=$_.Exception.Message}
        }
        $script:taskTrials += [pscustomobject]$taskTrial;Save-Mp4Summary
    }
}
function Assert-Mp4Short([switch]$ContainerSupplement,[switch]$PlaybackOnly) {
    Assert-ComparisonSnapshot
    $taskProfiles=if($PlaybackOnly){@($taskPlan.profiles | Where-Object {$_.container -eq 'mp4' -and $_.qualityLevel -eq 'balanced'})}else{@($taskPlan.profiles)}
    foreach($taskProfile in $taskProfiles){
        $taskFound=@($script:taskTrials | Where-Object {$_.name -eq $taskProfile.name})
        if($taskFound.Count -ne 1 -or ($taskFound[0].status -ne 'success' -and (-not $ContainerSupplement -or $taskFound[0].status -ne 'failed'))){throw 'Required short output has not completed successfully'}
        $taskTrial=$taskFound[0]
        if((Get-FileHash -LiteralPath $taskTrial.diagnostic -Algorithm SHA256).Hash -ne $taskTrial.diagnosticSha256 -or (Get-FileHash -LiteralPath $taskTrial.comparison -Algorithm SHA256).Hash -ne $taskTrial.comparisonSha256){throw 'Short evidence changed'}
        if((Get-Item -LiteralPath $taskTrial.output).LastWriteTimeUtc.ToString('o') -ne $taskTrial.outputModifiedUtc){throw 'Short media changed since validation'}
        Assert-Mp4Diagnostic ([IO.File]::ReadAllText($taskTrial.diagnostic) | ConvertFrom-Json) $taskProfile $taskTrial.output
        $taskQuality=[IO.File]::ReadAllText($taskTrial.comparison) | ConvertFrom-Json
        Assert-Mp4Comparison $taskQuality $taskProfile -ContainerSupplement:$ContainerSupplement
        if($ContainerSupplement){
            $taskProcess=$taskTrial.comparisonProcess
            if(($taskTrial.status -eq 'success') -ne ($taskQuality.audioComparisonPassed -eq $true) -or $null -eq $taskProcess -or $taskProcess.exitCode -notin @(0,1) -or $taskProcess.timedOut -or $taskProcess.error -or $taskProcess.cleanupError -or ($taskTrial.status -eq 'failed' -and ($taskProcess.exitCode -ne 1 -or $taskQuality.audioComparisonPassed -ne $false))){throw 'Supplement cannot admit an incomplete comparison or runtime failure'}
        }
        if(@($taskTrial.pcmEvidence).Count -ne 2 -or $taskTrial.pcmEvidenceError){throw 'Short PCM files were not completely recorded'}
        foreach($taskPcm in $taskTrial.pcmEvidence){if((Get-Item -LiteralPath $taskPcm.path).Length -ne $taskPcm.bytes -or (Get-FileHash -LiteralPath $taskPcm.path -Algorithm SHA256).Hash -ne $taskPcm.sha256){throw 'Recorded raw PCM evidence changed'}}
    }
}
function Save-ContainerComparisons {
    $taskPairs=@()
    foreach($taskCodec in $taskCodecs){
        $taskMp4=@($script:taskTrials | Where-Object {$_.name -eq "short-$taskCodec-balanced-mp4"})[0]
        $taskMkv=@($script:taskTrials | Where-Object {$_.name -eq "short-$taskCodec-balanced-mkv"})[0]
        $taskSamePoints=(@($taskMp4.quality.frames | ForEach-Object {$_.projectFrame}) -join ',') -ceq (@($taskMkv.quality.frames | ForEach-Object {$_.projectFrame}) -join ',')
        if(-not $taskSamePoints -or $taskMp4.projectSha256 -ne $taskMkv.projectSha256){throw 'Container control does not use identical project/reference points'}
        $taskPairs += [pscustomobject]@{codec=$taskCodec;quality='balanced';range=@(90,840);mp4TaskId=$taskMp4.taskId;mkvTaskId=$taskMkv.taskId;sameProjectAndPicturePoints=$taskSamePoints;
            mp4Bytes=$taskMp4.outputBytes;mkvBytes=$taskMkv.outputBytes;mp4TotalMs=$taskMp4.totalMs;mkvTotalMs=$taskMkv.totalMs;
            mp4PsnrDb=$taskMp4.quality.sampledRgbPsnrDb;mkvPsnrDb=$taskMkv.quality.sampledRgbPsnrDb;
            mp4RawGatePassed=$taskMp4.quality.audioComparisonPassed;mkvRawGatePassed=$taskMkv.quality.audioComparisonPassed;mp4PcmEvidence=$taskMp4.pcmEvidence;mkvPcmEvidence=$taskMkv.pcmEvidence;
            mp4Pcm=$taskMp4.quality.audioSlices;mkvPcm=$taskMkv.quality.audioSlices;mp4Timing=$taskMp4.outputTimingEvidence;mkvProbe=$taskMkv.outputProbe;
            note='Raw PCM pass/failure is retained separately. Containers use the same unshifted reference timeline; this record does not override any failed gate. Byte counts and quality differences are descriptive, without size/speed gate or encoder-quality recalibration.'}
    }
    Save-ComparisonJson "$taskExperiment\container-comparisons.json" $taskPairs
}
function Assert-Mp4Review {
    Assert-Mp4Short
    if($taskConfig.shortReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.shortReviewEvidence.path) -or [string]::IsNullOrWhiteSpace($taskConfig.shortReviewEvidence.sha256)){throw 'Full requires explicit manual short picture review with evidence path/SHA256'}
    $taskPath=[IO.Path]::GetFullPath([string]$taskConfig.shortReviewEvidence.path)
    if((Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash -ne $taskConfig.shortReviewEvidence.sha256){throw 'Short review evidence SHA256 mismatch'}
    $taskSelection=[pscustomobject]@{schemaVersion=1;shortReviewed=$true;evidencePath=$taskPath;evidenceSha256=$taskConfig.shortReviewEvidence.sha256;shortTasks=@($script:taskTrials | Where-Object {-not $_.full} | ForEach-Object {$_.taskId});fullCodec='libx264';fullQuality='current';fullContainer='mp4'}
    if(Test-Path -LiteralPath "$taskExperiment\full-approval.json"){
        $taskSaved=[IO.File]::ReadAllText("$taskExperiment\full-approval.json") | ConvertFrom-Json | ConvertTo-Json -Depth 12 -Compress
        if(($taskSelection | ConvertTo-Json -Depth 12 -Compress) -cne $taskSaved){throw 'Full approval changed'}
    }else{Save-ComparisonJson "$taskExperiment\full-approval.json" $taskSelection}
}
function Get-Mp4KnownStartFailure($Report) {
    # This is the one diagnosed AAC onset loss, not a generic exception for failed comparisons.
    Assert-Mp4Comparison $Report ([pscustomobject]@{start=0;end=930}) -ContainerSupplement
    $taskSlice=@($Report.audioSlices)[0];$taskFailed=@($taskSlice.windows | Where-Object {$_.passed -ne $true})
    if($Report.audioComparisonPassed -ne $false -or $taskSlice.passed -ne $false -or $taskSlice.lagIdentifiable -ne $true -or $taskSlice.audioLagSamples -ne 0 -or $taskFailed.Count -ne 1 -or $taskFailed[0].centerSample -ne 0 -or $taskFailed[0].channel -ne 0 -or $taskFailed[0].samples -ne 6000){throw 'Supplement only recognizes the diagnosed first125ms left-channel AAC loss'}
    if([string]::IsNullOrWhiteSpace($taskSlice.referencePcmPath) -or [string]::IsNullOrWhiteSpace($taskSlice.actualPcmPath)){throw 'Missing unshifted PCM files for failed window attribution'}
    $taskReference=Get-Item -LiteralPath $taskSlice.referencePcmPath;$taskActual=Get-Item -LiteralPath $taskSlice.actualPcmPath
    if($taskReference.Length -ne 1488000*8 -or $taskActual.Length -ne $taskSlice.decodedSamples*8){throw 'Raw PCM bytes do not match the full stereo slice'}
    [pscustomobject]@{referencePath=$taskReference.FullName;referenceSha256=(Get-FileHash -LiteralPath $taskReference.FullName -Algorithm SHA256).Hash;actualPath=$taskActual.FullName;actualSha256=(Get-FileHash -LiteralPath $taskActual.FullName -Algorithm SHA256).Hash;actualBytes=$taskActual.Length;failedWindow=$taskFailed[0]}
}
function Assert-Mp4SupplementReview {
    Assert-Mp4Short -ContainerSupplement
    if($taskConfig.shortReviewed -ne $true -or [string]::IsNullOrWhiteSpace($taskConfig.shortReviewEvidence.path) -or [string]::IsNullOrWhiteSpace($taskConfig.shortReviewEvidence.sha256)){throw 'Supplement requires explicit developer review with path/SHA256'}
    $taskPath=[IO.Path]::GetFullPath([string]$taskConfig.shortReviewEvidence.path)
    if((Get-FileHash -LiteralPath $taskPath -Algorithm SHA256).Hash -ne $taskConfig.shortReviewEvidence.sha256){throw 'Supplement review SHA256 mismatch'}
    $taskReview=[IO.File]::ReadAllText($taskPath) | ConvertFrom-Json
    $taskIds=@($script:taskTrials | Where-Object {-not $_.full} | ForEach-Object {$_.taskId} | Sort-Object)
    if($taskReview.purpose -ne 'container-only-supplement' -or $taskReview.approved -ne $true -or $taskReview.rawPcmGatePassed -ne $false -or $taskReview.rawPcmLimitExclusive -ne 0.12 -or [string]::IsNullOrWhiteSpace($taskReview.notes) -or @($taskReview.reviewedTaskIds).Count -ne 8 -or ((@($taskReview.reviewedTaskIds | Sort-Object) -join ',') -cne ($taskIds -join ','))){throw 'Supplement review must explicitly retain raw12% failure and review these eight tasks'}
    if(@($script:taskTrials | Where-Object {-not $_.full -and $_.quality.audioComparisonPassed -eq $false}).Count -eq 0){throw 'No raw PCM failure exists; use the ordinary Full gate'}
    $taskEvidence=$taskReview.matchingMkvEvidence
    if([string]::IsNullOrWhiteSpace($taskEvidence.path) -or [string]::IsNullOrWhiteSpace($taskEvidence.sha256) -or (Get-FileHash -LiteralPath $taskEvidence.path -Algorithm SHA256).Hash -ne $taskEvidence.sha256){throw 'Matching MKV evidence is missing or changed'}
    $taskControl=[IO.File]::ReadAllText($taskEvidence.path) | ConvertFrom-Json
    if($taskControl.validPcmBitExact -ne $true -or $taskControl.allPcmBitExact -ne $true -or $taskControl.mp4RawGate -ne $false -or $taskControl.mkvRawGate -ne $false -or $taskControl.validSamplesPerChannel -ne 1488000 -or $taskControl.mp4Bytes -ne $taskControl.mkvBytes -or [string]::IsNullOrWhiteSpace($taskControl.mp4ValidSha256) -or $taskControl.mp4ValidSha256 -ne $taskControl.mkvValidSha256){throw 'Matching MKV does not confirm the same raw failure and unshifted PCM'}
    if(@($taskControl.files).Count -lt 5 -or [string]::IsNullOrWhiteSpace($taskControl.scope)){throw 'Matching control must bind its media evidence and scope'}
    foreach($taskFile in $taskControl.files){
        if([string]::IsNullOrWhiteSpace($taskFile.path) -or [string]::IsNullOrWhiteSpace($taskFile.sha256) -or (Get-FileHash -LiteralPath $taskFile.path -Algorithm SHA256).Hash -ne $taskFile.sha256){throw 'Matching control file changed'}
    }
    $taskControlReports=@($taskControl.files | Where-Object {[IO.Path]::GetFileName($_.path) -in @('comparison.json','matching-comparison.json')})
    $taskControlPcm=@($taskControl.files | Where-Object {[IO.Path]::GetFileName($_.path) -eq 'slice-0-actual.f32le'})
    if($taskControlReports.Count -ne 2 -or $taskControlPcm.Count -ne 2){throw 'Expected two hash-bound MP4/MKV comparison reports and actual PCM files'}
    $taskKnown=@(foreach($taskFile in $taskControlReports){Get-Mp4KnownStartFailure ([IO.File]::ReadAllText($taskFile.path) | ConvertFrom-Json)})
    if($taskKnown[0].referenceSha256 -ne $taskKnown[1].referenceSha256 -or $taskKnown[0].actualSha256 -ne $taskKnown[1].actualSha256 -or $taskKnown[0].actualBytes -ne $taskControl.mp4Bytes -or $taskKnown[1].actualBytes -ne $taskControl.mkvBytes -or @($taskControlPcm | Where-Object {$_.sha256 -ne $taskKnown[0].actualSha256}).Count){throw 'Control PCM bytes do not confirm an identical reference and decoded output'}
    $taskAttributions=@()
    foreach($taskTrial in @($script:taskTrials | Where-Object {-not $_.full})){
        $taskQuality=[IO.File]::ReadAllText($taskTrial.comparison) | ConvertFrom-Json
        if($taskQuality.audioComparisonPassed -eq $true){continue}
        if($taskTrial.range[0] -ne 0 -or $taskTrial.range[1] -ne 930){throw 'No matching known-failure control for this range'}
        $taskActual=Get-Mp4KnownStartFailure $taskQuality
        if($taskActual.referenceSha256 -ne $taskKnown[0].referenceSha256 -or $taskActual.actualSha256 -ne $taskKnown[0].actualSha256){throw "Raw failure is not bit-identical to the diagnosed MKV control: $($taskTrial.name)"}
        $taskAttributions += [pscustomobject]@{name=$taskTrial.name;taskId=$taskTrial.taskId;comparisonSha256=$taskTrial.comparisonSha256;pcm=$taskActual;matchingMkvEvidence=$taskEvidence}
    }
    if($taskAttributions.Count -eq 0){throw 'No known raw failure was attributed; use the ordinary Full gate'}
    $taskApproval=[pscustomobject]@{kind='container-only-supplement';originalRawPcmGatePassed=$false;failureAttributions=$taskAttributions;review=$taskPath;reviewSha256=$taskConfig.shortReviewEvidence.sha256;matchingMkvEvidence=$taskEvidence;taskIds=$taskIds;fullCodec='libx264';fullQuality='current';fullContainer='mp4';note='Allows one supplemental container validation only. Original short failures remain failed. Full comparison still uses the unchanged strict criteria.'}
    if(Test-Path -LiteralPath "$taskExperiment\full-supplement-approval.json"){throw 'Supplemental full approval was already used; do not duplicate the full export'}
    Save-ComparisonJson "$taskExperiment\full-supplement-approval.json" $taskApproval
}
function Invoke-Mp4Playback {
    Assert-Mp4Short -PlaybackOnly
    if(-not $taskPlayer -or -not (Test-Path -LiteralPath $taskPlayer)){throw 'Configure the preinstalled ffplay.exe path before Prepare; no installation or fallback desktop is allowed'}
    if(Test-Path -LiteralPath "$taskExperiment\playback.json"){throw 'Playback has already been attempted; preserve that result'}
    $taskPlayback=[ordered]@{dispatchJobId=$env:FRAMERAI_TEST_JOB_ID;account=$taskSessionContext.Account;userSid=$taskSessionContext.UserSid;session=$taskSession;player=$taskPlayer;sha256=(Get-FileHash -LiteralPath $taskPlayer -Algorithm SHA256).Hash;status='running';tests=@();error=$null;
        coverage='Muted ffplay public CLI opens at head/middle/tail. Tail plays to EOF. Exit status is recorded; no slider drag automation, physical audio check or universal device compatibility claim.'}
    try {
        Invoke-ComparisonProcess 'playback-version' $taskPlayer @('-version') 15
        $taskPlayback.version=[IO.File]::ReadAllText("$taskLogDir\playback-version\stdout.txt")+[IO.File]::ReadAllText("$taskLogDir\playback-version\stderr.txt")
        foreach($taskCodec in $taskCodecs){
            $taskTrial=@($script:taskTrials | Where-Object {$_.name -eq "short-$taskCodec-balanced-mp4"})[0];$taskDuration=$taskTrial.expectedFrames/30.
            foreach($taskPosition in @('head','middle','tail')){
                Assert-ComparisonSnapshot
                $taskStart=switch($taskPosition){'head'{0}'middle'{$taskDuration/2}'tail'{$taskDuration-2}}
                $taskArguments=@('-hide_banner','-loglevel','info','-an','-autoexit','-x','960','-y','540','-ss',$taskStart.ToString('0.000',[Globalization.CultureInfo]::InvariantCulture))
                if($taskPosition -ne 'tail'){$taskArguments+=@('-t','2')}
                $taskArguments+=$taskTrial.output;$taskName="playback-$taskCodec-$taskPosition"
                try {Invoke-ComparisonProcess $taskName $taskPlayer $taskArguments $taskPlan.budgets.playbackSeconds}
                finally {$taskPlayback.tests+=@($script:taskProcesses | Where-Object {$_.name -eq $taskName})}
            }
        }
        $taskPlayback.status='success'
    } catch {$taskPlayback.status='failed';$taskPlayback.error=$_.Exception.Message;throw}
    finally {Save-ComparisonJson "$taskExperiment\playback.json" $taskPlayback}
}
Push-Location -LiteralPath $ProjectRoot
try {
    $env:SDL_AUDIODRIVER='dummy';$env:QT_SCALE_FACTOR='1';$taskPlan=Get-Mp4Plan
    Save-ComparisonJson "$taskLogDir\configuration.json" $taskConfig
    if($Mode -eq 'Diagnose'){
        $taskDiagnostic=$taskConfig.diagnostic
        if($taskDiagnostic.pcmReference){
            $taskRawReference=[IO.Path]::GetFullPath([string]$taskDiagnostic.pcmReference)
            $taskRawActual=[IO.Path]::GetFullPath([string]$taskDiagnostic.pcmActual)
            if((Get-Item -LiteralPath $taskRawReference).Length -ne 768000 -or (Get-Item -LiteralPath $taskRawActual).Length -ne 768000){throw 'Raw diagnostic requires exactly two seconds of48kHz stereo f32le'}
            if(-not (Test-Path -LiteralPath $taskDiagnostic.controlMkv -PathType Leaf)){throw 'Raw diagnostic requires an existing MKV control'}
            Invoke-ComparisonProcess 'head-reference-encode' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-f','f32le','-ar','48000','-ac','2','-i',$taskRawReference,'-vn','-c:a','aac','-b:a','192k','-threads','2',"$taskLogDir\head-reference.m4a") 30
            Invoke-ComparisonProcess 'head-reference-decode' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-i',"$taskLogDir\head-reference.m4a",'-map','0:a:0','-t','2','-f','f32le','-acodec','pcm_f32le','-ac','2','-ar','48000',"$taskLogDir\head-roundtrip.f32le") 30
            Invoke-ComparisonProcess 'head-mkv-decode' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-i',$taskDiagnostic.controlMkv,'-map','0:a:0','-t','2','-f','f32le','-acodec','pcm_f32le','-ac','2','-ar','48000',"$taskLogDir\head-mkv.f32le") 30
            $taskEvidenceFiles=@($taskRawReference,$taskRawActual,"$taskLogDir\head-roundtrip.f32le","$taskLogDir\head-mkv.f32le") | ForEach-Object {[pscustomobject]@{path=$_;bytes=(Get-Item -LiteralPath $_).Length;sha256=(Get-FileHash -LiteralPath $_).Hash}}
            Save-ComparisonJson "$taskLogDir\head-diagnostic.json" ([pscustomobject]@{coverage='Two-second existing PCM and historical MKV head only; no alignment, gain or gate adjustment. This is not another full export.';files=$taskEvidenceFiles;controlMkv=$taskDiagnostic.controlMkv;controlBytes=(Get-Item -LiteralPath $taskDiagnostic.controlMkv).Length;controlModifiedUtc=(Get-Item -LiteralPath $taskDiagnostic.controlMkv).LastWriteTimeUtc.ToString('o')})
            Write-Host 'Head PCM and MKV control diagnostic collected; original gates remain unchanged.'
            return
        }
        if(-not $taskDiagnostic -or -not (Test-Path -LiteralPath $taskDiagnostic.project -PathType Leaf) -or -not (Test-Path -LiteralPath $taskDiagnostic.output -PathType Leaf)){throw 'Diagnose requires an existing diagnostic.project and diagnostic.output'}
        $taskEvidence=Join-Path $taskLogDir 'pcm-evidence';$taskReport=Join-Path $taskLogDir 'comparison.json'
        try {Invoke-ComparisonProcess 'diagnose-pcm' "$taskBuildDir\verify-export.exe" @($taskDiagnostic.project,$taskDiagnostic.output,[string]$taskDiagnostic.begin,[string]$taskDiagnostic.end,$taskReport,'--strict-audio','--audio-evidence-dir',$taskEvidence) 240}
        catch {if(-not (Test-Path -LiteralPath $taskReport) -or -not (Test-Path -LiteralPath "$taskEvidence\slice-0-reference.f32le")){throw}}
        $taskComparison=Get-Content -LiteralPath $taskReport -Raw -Encoding UTF8 | ConvertFrom-Json
        if($null -eq $taskComparison.audioComparisonPassed){throw 'Diagnostic did not complete PCM comparison'}
        Save-ComparisonJson "$taskLogDir\diagnostic.json" ([pscustomobject]@{coverage='Diagnostic collection only; comparison failures remain failures, no acceptance gate is overridden.';comparisonPassed=$taskComparison.audioComparisonPassed;report=$taskReport;evidence=$taskEvidence;projectSha256=(Get-FileHash -LiteralPath $taskDiagnostic.project).Hash;outputSha256=(Get-FileHash -LiteralPath $taskDiagnostic.output).Hash})
        # Isolate the unchanged AAC encoder's loss from timeline rendering; diagnostic only, never a gate override.
        Invoke-ComparisonProcess 'reference-aac-encode' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-f','f32le','-ar','48000','-ac','2','-i',"$taskEvidence\slice-0-reference.f32le",'-vn','-c:a','aac','-b:a','192k','-threads','2',"$taskLogDir\reference-aac.m4a") 60
        Invoke-ComparisonProcess 'reference-aac-decode' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-v','error','-i',"$taskLogDir\reference-aac.m4a",'-map','0:a:0','-f','f32le','-acodec','pcm_f32le','-ac','2','-ar','48000',"$taskLogDir\reference-roundtrip.f32le") 60
        if($taskDiagnostic.matchingMkv -eq $true){
            Invoke-ComparisonProcess 'matching-mkv' "$taskBuildDir\export-benchmark.exe" @('run',$taskDiagnostic.project,"$taskLogDir\matching.mkv","$taskLogDir\matching-result.json",'300','--codec','libx264','--quality','current','--container','mkv','--start',[string]$taskDiagnostic.begin,'--end',[string]$taskDiagnostic.end) 330
            try {Invoke-ComparisonProcess 'matching-mkv-compare' "$taskBuildDir\verify-export.exe" @($taskDiagnostic.project,"$taskLogDir\matching.mkv",[string]$taskDiagnostic.begin,[string]$taskDiagnostic.end,"$taskLogDir\matching-comparison.json",'--strict-audio','--audio-evidence-dir',"$taskLogDir\matching-pcm") 240}
            catch {if(-not (Test-Path -LiteralPath "$taskLogDir\matching-pcm\slice-0-actual.f32le")){throw}}
            Write-Host 'Matching MKV diagnostic retained; comparison status is recorded separately.'
        }
        Write-Host "PCM diagnostic collected; comparison passed: $($taskComparison.audioComparisonPassed)"
        return
    }
    if($Mode -eq 'Prepare'){
        if(Test-Path -LiteralPath $taskExperiment){throw 'Prepare requires a new experiment directory'}
        Invoke-ComparisonProcess 'prepare-mp4' "$taskBuildDir\export-benchmark.exe" @('prepare-mp4',$taskConfig.source,$taskConfig.externalAudio,$taskExperiment) $taskPlan.budgets.prepareSeconds
        Save-ComparisonJson "$taskExperiment\plan.json" $taskPlan
        Save-ComparisonJson "$taskExperiment\snapshot.json" (Get-ComparisonSnapshot)
        Invoke-ComparisonProcess 'ffmpeg-version' "$env:LOCALCUT_FFMPEG_BIN\ffmpeg.exe" @('-version') 15
        return
    }
    Assert-ComparisonSnapshot
    $taskManifest=[IO.File]::ReadAllText("$taskExperiment\manifest.json") | ConvertFrom-Json
    if($taskManifest.experiment -ne 'h264-mp4' -or $taskManifest.sourceProbe.format.filename -ne $taskConfig.source -or $taskManifest.externalAudioProbe.format.filename -ne $taskConfig.externalAudio -or $taskManifest.motionSourceStartFrame -ne 9000 -or $taskManifest.shortSourceFrames -ne 900 -or $taskManifest.shortProjectFrames -ne 930 -or $taskManifest.fullProjectFrames -ne $taskPlan.fullProjectFrames -or $taskManifest.gapStart -ne 240 -or $taskManifest.gapFrames -ne 30){throw 'Wrong MP4 experiment manifest/source/window/length'}
    if(Test-Path -LiteralPath "$taskExperiment\mp4-summary.json"){$script:taskTrials=@(([IO.File]::ReadAllText("$taskExperiment\mp4-summary.json") | ConvertFrom-Json).trials)}
    switch($Mode){
        'Short' {
            $taskFailures=@()
            foreach($taskProfile in $taskPlan.profiles){
                try {Invoke-Mp4Trial $taskProfile}
                catch {
                    $taskFailures += [pscustomobject]@{name=$taskProfile.name;error=$_.Exception.Message}
                    Write-Host "Retained failed trial: $($taskProfile.name): $($_.Exception.Message)"
                    if(@($script:taskProcesses | Where-Object {$_.cleanupError}).Count){throw 'Process cleanup failed; serial continuation is unsafe'}
                }
            }
            try {Save-ContainerComparisons}catch {$taskFailures += [pscustomobject]@{name='container-comparisons';error=$_.Exception.Message}}
            Save-ComparisonJson "$taskExperiment\short-completion.json" ([pscustomobject]@{attemptedProfiles=$taskPlan.profiles.Count;failures=$taskFailures;originalAcceptancePassed=($taskFailures.Count -eq 0);supplementalValidationIsSeparate=$true})
            if($taskFailures.Count){throw "Short matrix retained $($taskFailures.Count) failures. Original acceptance failed; no automatic Full approval."}
            Assert-Mp4Short
            Write-Host 'All eight short outputs passed. Manual frame review is required before the one software/current full MP4. Playback is a separate bounded mode.'
        }
        'Full' {
            Assert-Mp4Review
            Invoke-Mp4Trial ([pscustomobject]@{name='full-gap-libx264-current-mp4';codec='libx264';qualityLevel='current';container='mp4';start=0;end=$taskPlan.fullProjectFrames}) -Full
            Write-Host 'One software/current full MP4 passed complete integrity,29 distributed pictures and head/middle/tail PCM. Full images and external-player evidence still require review; NVENC full was not tested.'
        }
        'FullSupplement' {
            Assert-Mp4SupplementReview
            Invoke-Mp4Trial ([pscustomobject]@{name='full-gap-libx264-current-mp4';codec='libx264';qualityLevel='current';container='mp4';start=0;end=$taskPlan.fullProjectFrames}) -Full -Supplement
            Write-Host 'Supplemental full container validation completed. Original short raw PCM acceptance remains failed; this is not a normal Full gate pass.'
        }
        'Playback' {Invoke-Mp4Playback}
    }
} finally {
    Save-ComparisonJson "$taskLogDir\process-results.json" @($script:taskProcesses)
    $env:SDL_AUDIODRIVER=$taskSavedAudio;$env:QT_SCALE_FACTOR=$taskSavedScale
    Pop-Location
}
