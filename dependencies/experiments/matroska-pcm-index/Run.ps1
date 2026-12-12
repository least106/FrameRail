param(
 [Parameter(Mandatory)][string]$BuildDirectory,
 [Parameter(Mandatory)][string]$Fixtures,
 [Parameter(Mandatory)][string]$Sparse,
 [Parameter(Mandatory)][string]$SparseReference,
 [Parameter(Mandatory)][string]$OutputDirectory,
 [switch]$BufferControl
)
$ErrorActionPreference='Stop'
$build=(Resolve-Path -LiteralPath $BuildDirectory).Path
$fixturesRoot=(Resolve-Path -LiteralPath $Fixtures).Path
$sparsePath=(Resolve-Path -LiteralPath $Sparse).Path
$sparseRef=(Resolve-Path -LiteralPath $SparseReference).Path
$out=[IO.Path]::GetFullPath($OutputDirectory)
$experiment=$PSScriptRoot
. (Join-Path $experiment '../../../scripts/Enter-Dev.ps1')
. (Join-Path $experiment '../../../scripts/Test-Session.ps1')
$here=[Diagnostics.Process]::GetCurrentProcess().SessionId
function Get-CurrentRdp {
 $session=@(Get-IsolatedTestSessions|Where-Object {$_.Id -eq $here -and $_.State -eq 0 -and $_.Protocol -eq 2 -and $_.UserSid})
 if($session.Count -ne 1){throw 'Run directly from an active, logged-in RDP desktop'}
 return $session[0]
}
$session=Get-CurrentRdp
$exe=Join-Path $build 'bin/matroska-pcm-index.exe'
$module=Join-Path $build 'bin/avformat-63.dll'
if(Test-Path -LiteralPath $out){throw "Results directory already exists: $out"}
New-Item -ItemType Directory -Path $out|Out-Null
$inputs=@{continuous=Join-Path $fixturesRoot 'video-pcm.mkv';sparse=$sparsePath}
$refs=@{continuous=$fixturesRoot;sparse=$sparseRef}
$manifest=Get-Content -Encoding UTF8 -LiteralPath (Join-Path $fixturesRoot 'fixtures.json') -Raw|ConvertFrom-Json
foreach($f in $manifest.files){if((Get-FileHash -LiteralPath (Join-Path $fixturesRoot $f.name)).Hash -ne $f.sha256){throw "Changed fixture $($f.name)"}}
$sparseMeta=Get-Content -Encoding UTF8 -LiteralPath (Join-Path $sparseRef 'reference.json') -Raw|ConvertFrom-Json
foreach($h in $sparseMeta.sha256.PSObject.Properties){if((Get-FileHash -LiteralPath (Join-Path $sparseRef $h.Name)).Hash -ne $h.Value){throw "Changed reference $($h.Name)"}}
$state=[ordered]@{status='running';session=$here;account=$session.Account;protocol=$session.Protocol;exe=(Get-FileHash $exe).Hash;module=(Get-FileHash $module).Hash;modulePath=$module;sparseSha256=(Get-FileHash $sparsePath).Hash;cache='retained after explicit warmup';began=[DateTimeOffset]::Now.ToString('o');runs=@()}
function Save-Run { $state|ConvertTo-Json -Depth 5|Set-Content -LiteralPath (Join-Path $out 'run.json') -Encoding UTF8 }
function Invoke-Trial([string]$Arm,[string]$Fixture,[string]$Case,[string]$Pass){
 $null=Get-CurrentRdp
 $id=$Pass+'-'+$Fixture+'-'+$Arm
 $report=Join-Path $out ($id+'.json')
 $argv=@($Arm,$Case,$inputs[$Fixture],$refs[$Fixture],$report,$Fixture)
 $quoted=@($argv|ForEach-Object {if($_.Contains('"')){throw 'Quote in argument'};'"'+$_+'"'})
 $p=Start-Process -FilePath $exe -WorkingDirectory $ProjectRoot -ArgumentList $quoted -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $out ($id+'.out')) -RedirectStandardError (Join-Path $out ($id+'.err'))
 try{
  [void]$p.Handle
  if(-not $p.WaitForExit(180000)){$p.Kill();$p.WaitForExit();throw "$id timed out"}
  $p.WaitForExit()
  $code=$p.ExitCode
 }finally{$p.Dispose()}
 $state.runs+=@{id=$id;arm=$Arm;case=$Case;fixture=$Fixture;pass=$Pass;exit=$code};Save-Run
 if($code -ne 0){Get-Content -LiteralPath (Join-Path $out ($id+'.err')) -Tail 3;throw "$id failed with $code"}
 $actual=Get-Content -LiteralPath $report -Encoding UTF8 -Raw|ConvertFrom-Json
 if($actual.status -ne 'passed' -or $actual.session -ne $here -or [IO.Path]::GetFullPath($actual.avformat) -ne $module){throw "Unexpected binary/session in $id"}
}
try{
 Save-Run
 $arms=if($BufferControl){@('packets','buffer32k')}else{@('packets','exact','buffer64')}
 for($round=0;$round -le 3;$round++){
  $pass=if($round -eq 0){'warmup'}else{'round'+$round}
  $shift=[Math]::Max(0,$round-1)
  for($j=0;$j -lt $arms.Count;$j++){
   $arm=$arms[($j+$shift)%$arms.Count]
   $files=if($round%2){@('sparse','continuous')}else{@('continuous','sparse')}
   foreach($fixture in $files){Invoke-Trial $arm $fixture 'timing' $pass}
  }
  Write-Output "$pass complete"
 }
 foreach($case in @('trace','edges','cancel1','cancel2','cancel3')){
  $kind=if($case -like 'cancel*'){'cancel'}else{$case}
  foreach($fixture in @('continuous','sparse')){foreach($arm in $arms){Invoke-Trial $arm $fixture $kind $case}}
  Write-Output "$case complete"
 }
 if((Get-FileHash $exe).Hash -ne $state.exe -or (Get-FileHash $module).Hash -ne $state.module){throw 'Experiment binaries changed'}
 $state.status='passed'
}catch{$state.status='failed';$state['error']=$_.Exception.Message;throw}
finally{$state['ended']=[DateTimeOffset]::Now.ToString('o');Save-Run}
