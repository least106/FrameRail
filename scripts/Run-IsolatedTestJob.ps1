param([Parameter(Mandatory=$true)][string]$TestRoot)
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath($TestRoot)
$taskPointer=Get-Content -LiteralPath "$taskRoot\.jobs\request.json" -Raw | ConvertFrom-Json
$taskId=([guid]$taskPointer.id).ToString('N')
$taskDir=Join-Path $taskRoot ".jobs\$taskId"
# A scheduled task started manually must not replay an old request.
if((Test-Path -LiteralPath "$taskDir\started.json") -or (Test-Path -LiteralPath "$taskDir\result.json")){
 throw 'This isolated test request has already started or finished. Dispatch a new job.'
}
$taskClaim=[IO.File]::Open("$taskDir\claimed",'CreateNew','Write','None')
$taskClaim.Dispose()
$taskCode=1;$taskError=$null;$taskMode=$null;$taskLive=$null
$taskSession=[Diagnostics.Process]::GetCurrentProcess().SessionId
$taskIdentity=[Security.Principal.WindowsIdentity]::GetCurrent()
try {
 $taskRequest=Get-Content -LiteralPath "$taskDir\request.json" -Raw | ConvertFrom-Json
 $taskMode=$taskRequest.mode
 $env:FRAMERAI_TEST_CONTEXT="$taskDir\request.json"
 $env:FRAMERAI_TEST_JOB_ID=$taskId
 . "$PSScriptRoot\Test-Session.ps1"
 $taskLive=Assert-IsolatedTestSession
 $taskPrincipal=New-Object Security.Principal.WindowsPrincipal($taskIdentity)
 [pscustomobject]@{id=$taskId;mode=$taskMode;user=$env:USERNAME;account=$taskIdentity.Name;userSid=$taskIdentity.User.Value;session=$taskSession;protocol=$taskLive.Protocol;station=$taskLive.StationName;originSessionId=$taskRequest.originSessionId;adminToken=$taskPrincipal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator);started=(Get-Date -Format o)} |
  ConvertTo-Json | Set-Content -LiteralPath "$taskDir\started.json" -Encoding UTF8
 if($taskMode -eq 'Probe'){
  $taskDesktopSource=@"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class FrameRaiProbeDesktop {
 [DllImport("user32.dll",SetLastError=true)] static extern IntPtr OpenInputDesktop(uint flags,bool inherit,uint access);
 [DllImport("user32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern bool GetUserObjectInformation(IntPtr handle,int index,StringBuilder value,int length,out int required);
 [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr handle);
 public static string Read() {
  IntPtr handle=OpenInputDesktop(0,false,1);
  if(handle==IntPtr.Zero)throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
  try {int required;var text=new StringBuilder(256);if(!GetUserObjectInformation(handle,2,text,text.Capacity*2,out required))throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());return text.ToString();}finally{CloseDesktop(handle);}
 }
}
"@
  Add-Type -TypeDefinition $taskDesktopSource
  $taskDesktop=[FrameRaiProbeDesktop]::Read()
  if($taskDesktop -ne 'Default'){throw "Input desktop is $taskDesktop; unlock the remote desktop before GUI testing."}
  [pscustomobject]@{id=$taskId;account=$taskIdentity.Name;userSid=$taskIdentity.User.Value;session=$taskSession;protocol=$taskLive.Protocol;station=$taskLive.StationName;inputDesktop=$taskDesktop;testRootWritable=$true;note='Execution identity and input desktop checked. This does not prove a non-black rendered screen or a complete GUI test pass.'} | ConvertTo-Json | Set-Content -LiteralPath "$taskDir\probe.json" -Encoding UTF8
  'Isolated execution identity, writable job directory and Default input desktop OK.' | Set-Content -LiteralPath "$taskDir\output.txt" -Encoding UTF8
 } else {
  $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Run-IsolatedTestSuite.ps1",'-TestRoot',$taskRoot)
  switch($taskMode){
   {$_ -in @('DecodeCorrectness','DecodeShort','DecodeFull','DecodeRegression','DecodeFallback','DecodeSourcePerformance','DecodeSourceDiagnostic','DecodeSourceCorrectness','DecodeSourcePcm','DecodeSourceLongPcm','DecodeSourceHeadSeek','DecodeStartupLegacy','DecodeStartupDiagnostic','DecodeStartupBefore','DecodeStartupAfter','DecodeStartupDiagnosticAfter','DecodeStartupCorrectness','DecodeStartupFallback','DecodeStartupRegression')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-DecodeComparison.ps1",'-Mode',$taskMode.Substring(6))
   }
   {$_ -in @('StillImages','StillRegression','StillAcceptance')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-StillImages.ps1",'-Mode',$taskMode.Substring(5))
   }
   'CompressedAudioPrepare' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",'-CompressedAudioBoundary','-PrepareOnly','-TestRoot',$taskRoot)
   }
   {$_ -in @('MixedAssetChange','InvalidRelocation','CompressedAudioBoundary','ReimportMp4','ReimportMonitor')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",('-'+$taskMode),'-TestRoot',$taskRoot)
   }
   'ExportSourceChange' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",'-ExportSourceChange','-TestRoot',$taskRoot)
   }
   'Bt601Color' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",'-Bt601Color','-TestRoot',$taskRoot)
   }
   'PreviewColor' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",'-PreviewColor','-TestRoot',$taskRoot)
   }
   'MixedTimeline' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-MixedTimeline.ps1",'-TestRoot',$taskRoot)
   }
   'PreviewPcmIndex' {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-PreviewPcmIndex.ps1",'-TestRoot',$taskRoot)
   }
   'Smoke' {}
   'Full' {$taskArgs+='-Full'}
   {$_ -in @('AppearanceDiagnostic','Appearance','AppearanceMatrix')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-Appearance.ps1")
    if($taskMode -eq 'AppearanceDiagnostic'){$taskArgs+='-Diagnostic'}
    if($taskMode -eq 'Appearance'){$taskArgs+='-Quick'}
   }
   {$_ -in @('ExportRegression','ExportChoices','ExportShort','ExportFullDirect','ExportFullGap','ExportAnalysis','ExportThreadsPrepare','ExportThreadsInspect','ExportThreadsShort','ExportThreadsFullDirect','ExportThreadsFullGap')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-Export.ps1",'-Mode',$taskMode.Substring(6))
    if($taskMode -like 'ExportThreads*'){$taskArgs+=@('-Configuration','.deps/export-threads-config.json')}
   }
   {$_ -in @('AacShort','AacFull')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-AacAcceptance.ps1",'-Mode',$taskMode.Substring(3),'-Configuration','.deps/aac-acceptance-config.json')
   }
   {$_ -in @('AacDiagnose','AacCandidate')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-AacExport.ps1",'-Mode',$taskMode.Substring(3),'-Configuration','.deps/aac-export-config.json')
   }
   {$_ -in @('Mp4Diagnose','Mp4Prepare','Mp4Short','Mp4Full','Mp4FullSupplement','Mp4Playback')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-Mp4Export.ps1",'-Mode',$taskMode.Substring(3),'-Configuration','.deps/mp4-export-config.json')
   }
   {$_ -in @('QualityPrepare','QualityInspect','QualityShort','QualityFull')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-QualityComparison.ps1",'-Mode',$taskMode.Substring(7),'-Configuration','.deps/quality-comparison-config.json')
   }
   {$_ -in @('EncoderPrepare','EncoderInspect','EncoderCalibrate','EncoderShort','EncoderFullDirect','EncoderFullGap')} {
    $taskArgs=@('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\Test-EncoderComparison.ps1",'-Mode',$taskMode.Substring(7),'-Configuration','.deps/encoder-comparison-config.json')
   }
   default {throw 'Unknown isolated test mode'}
  }
  $null=Assert-IsolatedTestSession
  # Native calls update the global value in nested PowerShell 5.1 scripts.
  $global:LASTEXITCODE=$null
  $ErrorActionPreference='Continue'
  & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" @taskArgs *> "$taskDir\output.txt"
  $taskNativeCode=$global:LASTEXITCODE
  $ErrorActionPreference='Stop'
  if($null -eq $taskNativeCode -or $taskNativeCode -ne 0){throw "Tests exited with code $taskNativeCode"}
 }
 $taskCode=0
} catch {$taskError=$_.Exception.Message}
[pscustomobject]@{id=$taskId;mode=$taskMode;exitCode=$taskCode;error=$taskError;user=$env:USERNAME;account=$taskIdentity.Name;userSid=$taskIdentity.User.Value;session=$taskSession;finished=(Get-Date -Format o);output="$taskDir\output.txt"} |
 ConvertTo-Json | Set-Content -LiteralPath "$taskDir\result.tmp" -Encoding UTF8
Move-Item -LiteralPath "$taskDir\result.tmp" -Destination "$taskDir\result.json"
exit $taskCode
