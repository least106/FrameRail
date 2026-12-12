param(
 [Parameter(Mandatory)][string[]]$TimingReports,
 [Parameter(Mandatory)][string]$TraceReport,
 [Parameter(Mandatory)][string]$OutputPath,
 [string]$GapTraceReport
)
$ErrorActionPreference='Stop'
if($TimingReports.Count -ne 3 -or @($TimingReports|Sort-Object -Unique).Count -ne 3){throw 'Expected three separate formal rounds'}
if(Test-Path -LiteralPath $OutputPath){throw "Summary already exists: $OutputPath"}
$values=[ordered]@{}
$totalWindows=0
foreach($path in $TimingReports){
 $run=Get-Content -Encoding UTF8 -Raw -LiteralPath $path|ConvertFrom-Json
 if($run.status -ne 'success' -or $run.mode -ne 'timing'){throw "Incomplete timing report: $path"}
 $release=@($run.measurements|Where-Object {$_.case -eq 'ruler-release-paint' -and $_.fixture -eq 'muxed'})
 $control=@($run.measurements|Where-Object {$_.case -eq 'ruler-release-paint' -and $_.fixture -eq 'video-only-control'})
 if($release.Count -ne 1 -or $control.Count -ne 1 -or $release[0].frame -ne $control[0].frame -or
    $release[0].rgbSha256 -notmatch '^[a-fA-F0-9]{64}$' -or $release[0].rgbSha256 -ne $control[0].rgbSha256){throw "Drag control did not present the same frame: $path"}
 foreach($row in $run.measurements){
  if($row.pcm){
   if(-not $row.pcm.passed -or $row.pcm.bestLagSamples -ne 0 -or $row.pcm.maxError -ge $row.pcm.limit){throw "PCM check failed: $path"}
   $totalWindows++
  }
  $key=$row.fixture+'/'+$row.case
  if($row.case -in @('exact-repeat','indexed-nearby','sdl-indexed')){$key+='/'+$row.frame}
  if($row.case -eq 'program-drag-frame-sdl'){$key+=if($row.frame -eq $release[0].frame){'/release'}else{'/playing'}}
  if(-not $values.Contains($key)){$values[$key]=@()}
  $values[$key]+=[double]$row.milliseconds
 }
}
$medians=[ordered]@{}
foreach($key in $values.Keys){
 $sorted=@($values[$key]|Sort-Object)
 if($sorted.Count -ne 3){throw "Missing or repeated timing series: $key"}
 $medians[$key]=[ordered]@{roundsMs=$values[$key];medianMs=$sorted[1];minMs=$sorted[0];maxMs=$sorted[2]}
}
$trace=Get-Content -Encoding UTF8 -Raw -LiteralPath $TraceReport|ConvertFrom-Json
if($trace.status -ne 'success' -or $trace.mode -ne 'trace' -or $totalWindows -ne 96){throw 'Incomplete long PCM matrix'}
$observations=@($trace.measurements|Where-Object {$_.indexRead -or $_.inFlight})
$summary=[ordered]@{formalReports=$TimingReports;traceReport=$TraceReport;formalPcmWindows=$totalWindows;
 timings=$medians;indexAndCancellation=$observations}
if($GapTraceReport){
 $gap=Get-Content -LiteralPath $GapTraceReport -Encoding UTF8 -Raw | ConvertFrom-Json
 $cancel=@($gap.measurements|Where-Object case -eq 'cancel-in-gap')
 $retry=@($gap.measurements|Where-Object case -eq 'retry-in-prefix')
 if($gap.status -ne 'success' -or $gap.mode -ne 'gap-trace' -or $cancel.Count -ne 1 -or $retry.Count -ne 1 -or
    -not $cancel[0].indexRead.cancelled -or $cancel[0].requestedAtAudioPtsMs -ne 3007 -or
    $cancel[0].indexRead.lastAudioPtsMs -ne $cancel[0].requestedAtAudioPtsMs -or
    -not $retry[0].pcm.passed -or $retry[0].pcm.bestLagSamples -ne 0){throw "Sparse PCM cancellation failed: $GapTraceReport"}
 $summary['sparseCancellation']=[ordered]@{report=$GapTraceReport;cancel=$cancel[0];retry=$retry[0]}
}
$summary | ConvertTo-Json -Depth 9 | Set-Content -Encoding UTF8 -LiteralPath $OutputPath
