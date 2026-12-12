param(
 [Parameter(Mandatory)][string]$DailyExe,
 [Parameter(Mandatory)][string]$FallbackExe,
 [Parameter(Mandatory)][string]$DailyRepository,
 [Parameter(Mandatory)][string]$DailyObserverRepository,
 [Parameter(Mandatory)][string]$FallbackRepository,
 [Parameter(Mandatory)][string]$Sparse,
 [Parameter(Mandatory)][string]$BlockGroup,
 [Parameter(Mandatory)][string]$SparseReference,
 [Parameter(Mandatory)][string]$OutputDirectory
)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../../../scripts/Enter-Dev.ps1')
. (Join-Path $PSScriptRoot '../../../scripts/Test-Session.ps1')
$sessionId=[Diagnostics.Process]::GetCurrentProcess().SessionId
function Get-CurrentRdp {
 $match=@(Get-IsolatedTestSessions|Where-Object {$_.Id -eq $sessionId -and $_.State -eq 0 -and $_.Protocol -eq 2 -and $_.UserSid})
 if($match.Count -ne 1){throw 'PCM desktop tests require an active RDP session'}
 return $match[0]
}
$session=Get-CurrentRdp
$original=(Resolve-Path -LiteralPath $Sparse).Path
$group=(Resolve-Path -LiteralPath $BlockGroup).Path
$refs=(Resolve-Path -LiteralPath $SparseReference).Path
$daily=(Resolve-Path -LiteralPath $DailyRepository).Path
$observer=(Resolve-Path -LiteralPath $DailyObserverRepository).Path
$fallback=(Resolve-Path -LiteralPath $FallbackRepository).Path
$stockExe=(Resolve-Path -LiteralPath $DailyExe).Path
$privateExe=(Resolve-Path -LiteralPath $FallbackExe).Path
$out=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $out){throw "Output already exists: $out"}
function Get-Sha([string]$path){return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash}
if((Get-Sha "$daily/mltavformat.dll") -ne (Get-Sha "$observer/mltavformat.dll")){throw 'Daily and observed PCM readers differ'}
if((Get-Sha "$observer/mltsdl2.dll") -ne (Get-Sha "$fallback/mltsdl2.dll")){throw 'SDL retry observers differ'}
if((Get-Sha $stockExe) -ne (Get-Sha $privateExe)){throw 'Test executables differ'}
$stockAv=Get-Sha "$DepsPrefix/bin/avformat-63.dll"
$privateAv=Get-Sha (Join-Path (Split-Path $privateExe) 'avformat-63.dll')
$manifest=Get-Content -Raw -Encoding UTF8 -LiteralPath "$refs/reference.json"|ConvertFrom-Json
foreach($item in $manifest.sha256.PSObject.Properties){
 if((Get-Sha (Join-Path $refs $item.Name)) -ne $item.Value){throw "Reference changed: $($item.Name)"}
}
[void](New-Item -ItemType Directory -Path $out)
$env:SDL_AUDIODRIVER='dummy'
$env:FRAMERAI_HEADER_TRACE='1'
$state=[ordered]@{session=$sessionId;protocol=$session.Protocol;account=$session.Account;
 inputs=@{sparse=(Get-Sha $original);blockGroup=(Get-Sha $group)};dailyAvformat=$stockAv;fallbackAvformat=$privateAv;
 exe=(Get-Sha $stockExe);sdlObserver=(Get-Sha "$observer/mltsdl2.dll");
 dailyModule=(Get-Sha "$daily/mltavformat.dll");fallbackModule=(Get-Sha "$fallback/mltavformat.dll");runs=@();status='running'}
try{
 foreach($arm in @('direct','candidate','baseline')){
  foreach($mode in @('sparse-sweep','sparse-retry')){
   $null=Get-CurrentRdp
   if($arm -eq 'baseline'){$env:LOCALCUT_PREVIEW_PCM_INDEX='0'}else{[Environment]::SetEnvironmentVariable('LOCALCUT_PREVIEW_PCM_INDEX',$null,'Process')}
   $exe=if($arm -ne 'baseline'){$privateExe}else{$stockExe}
   $env:MLT_REPOSITORY=if($arm -ne 'baseline'){$fallback}elseif($mode -eq 'sparse-retry'){$observer}else{$daily}
   $id="$arm-$mode"
   $report=Join-Path $out "$id.json"
   $argv=@($mode,$arm,$original,$original,$refs,$refs,$group,$report)
   $quoted=@($argv|ForEach-Object {if($_.Contains('"')){throw 'Quote in argument'};'"'+$_+'"'})
   $p=Start-Process -FilePath $exe -ArgumentList $quoted -WorkingDirectory $ProjectRoot -WindowStyle Hidden -PassThru -RedirectStandardOutput "$out/$id.out" -RedirectStandardError "$out/$id.err"
   try{
    [void]$p.Handle
    if(!$p.WaitForExit(600000)){$p.Kill();$p.WaitForExit();throw "$id timed out"}
    $p.WaitForExit()
    $code=$p.ExitCode
   }finally{$p.Dispose()}
   $r=Get-Content -Raw -LiteralPath $report -Encoding UTF8|ConvertFrom-Json
   $state.runs+=@{id=$id;exit=$code;status=$r.status}
   Write-Output "$id $code $($r.status)"
   if($code -ne 0 -or $r.status -ne 'passed'){throw "$id failed. See $report"}
   $expectedAv=if($arm -ne 'baseline'){$privateAv}else{$stockAv}
   if((Get-Sha $r.avformat) -ne $expectedAv -or
      [IO.Path]::GetFullPath($r.avPlugin) -ine (Join-Path $env:MLT_REPOSITORY 'mltavformat.dll') -or
      [IO.Path]::GetFullPath($r.sdlPlugin) -ine (Join-Path $env:MLT_REPOSITORY 'mltsdl2.dll')){throw "$id loaded unexpected runtime"}
  }
 }
 $state.status='passed'
}catch{
 $state.status='failed'
 $state['error']=$_.Exception.Message
 throw
}finally{
 $state|ConvertTo-Json -Depth 5|Set-Content -LiteralPath "$out/run.json" -Encoding UTF8
}
