param(
 [Parameter(Mandatory)][string]$BuildDirectory,
 [Parameter(Mandatory)][string]$Fixtures,
 [Parameter(Mandatory)][string]$Sparse,
 [Parameter(Mandatory)][string]$SparseReference,
 [Parameter(Mandatory)][string]$OutputDirectory,
 [ValidateSet('pilot','paired')][string]$Run='paired',
 [switch]$ReverseOrder,
 [string]$DailyExe,
 [string]$CorrectnessDirectory
)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../../../scripts/Enter-Dev.ps1')
. (Join-Path $PSScriptRoot '../../../scripts/Test-Session.ps1')
$root=(Resolve-Path -LiteralPath $BuildDirectory).Path
$continuousRef=(Resolve-Path -LiteralPath $Fixtures).Path
$continuous=Join-Path $continuousRef 'video-pcm.mkv'
$sparseFile=(Resolve-Path -LiteralPath $Sparse).Path
$sparseRef=(Resolve-Path -LiteralPath $SparseReference).Path
$short=(Resolve-Path -LiteralPath (Join-Path $root 'blockgroup.mkv')).Path
$out=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $out){throw "Output exists: $out"}
$exe=Join-Path $root 'ff/bin/matroska-preview-benchmark.exe'
$dll=Join-Path $root 'ff/bin/avformat-63.dll'
$sessionId=[Diagnostics.Process]::GetCurrentProcess().SessionId
function Test-Desktop {
 $active=@(Get-IsolatedTestSessions|Where-Object {$_.Id -eq $sessionId -and $_.State -eq 0 -and $_.Protocol -eq 2 -and $_.UserSid})
 if($active.Count -ne 1){throw 'Run directly from an active RDP desktop'}
 return $active[0]
}
$session=Test-Desktop
if([bool]$DailyExe -ne [bool]$CorrectnessDirectory){throw 'Supply DailyExe and CorrectnessDirectory together for a daily-runtime comparison'}
if($DailyExe){$DailyExe=(Resolve-Path -LiteralPath $DailyExe).Path}
foreach($key in @('MLT_AVFORMAT_HWACCEL','MLT_AVFORMAT_HWACCEL_DEVICE','MLT_AVFORMAT_HWACCEL_PPS','LOCALCUT_DECODE_DIAGNOSTIC','LOCALCUT_PREVIEW_TIMING','FRAMERAI_HEADER_TRACE')){
 [Environment]::SetEnvironmentVariable($key,$null,'Process')
}
$env:SDL_AUDIODRIVER='dummy'
$stock=$env:MLT_REPOSITORY
$state=[ordered]@{status='running';session=$sessionId;protocol=$session.Protocol;account=$session.Account;sid=$session.UserSid;
 reverseOrder=[bool]$ReverseOrder;started=[DateTimeOffset]::Now.ToString('o');cache='retained after warm-up; fresh Editor per target';exe=(Get-FileHash $exe).Hash;
 avformat=(Get-FileHash $dll).Hash;modules=@{};inputs=@{};runs=@()}
$manifest=Get-Content -LiteralPath (Join-Path $continuousRef 'fixtures.json') -Raw -Encoding UTF8|ConvertFrom-Json
foreach($item in $manifest.files){
 $hash=(Get-FileHash -LiteralPath (Join-Path $continuousRef $item.name)).Hash
 if($hash -ne $item.sha256){throw "Fixture mismatch: $($item.name)"}
 $state.inputs[$item.name]=$hash
}
$sparseManifest=Get-Content -LiteralPath (Join-Path $sparseRef 'reference.json') -Raw -Encoding UTF8|ConvertFrom-Json
if(!$sparseManifest.keptTail -or $sparseManifest.nativeLength -lt $sparseManifest.decodedPacketEnd){
 throw 'Prepare the sparse reference with --keep-tail for the final resampling window'
}
foreach($item in $sparseManifest.sha256.PSObject.Properties){
 $hash=(Get-FileHash -LiteralPath (Join-Path $sparseRef $item.Name)).Hash
 if($hash -ne $item.Value){throw 'Sparse reference changed'}
 $state.inputs['sparse-'+$item.Name]=$hash
}
$state.inputs['sparse.mkv']=(Get-FileHash -LiteralPath $sparseFile).Hash
$state.inputs['blockgroup.mkv']=(Get-FileHash -LiteralPath $short).Hash
foreach($arm in @('baseline','candidate')){
 $repo=Join-Path $root $arm
 $state.modules[$arm]=(Get-FileHash (Join-Path $repo 'mltavformat.dll')).Hash
 foreach($f in Get-ChildItem -LiteralPath $stock -File){
  if($f.Name -eq 'mltavformat.dll'){continue}
  if((Get-FileHash (Join-Path $repo $f.Name)).Hash -ne (Get-FileHash (Join-Path "$root/baseline" $f.Name)).Hash){throw "Other module differs: $($f.Name)"}
 }
}
if($state.modules.baseline -ne (Get-FileHash (Join-Path $stock 'mltavformat.dll')).Hash){throw 'Baseline must use the installed MLT reader'}
$state.modules['sdlObserver']=(Get-FileHash (Join-Path $root 'baseline/mltsdl2.dll')).Hash
if($DailyExe){
 $gatePath=(Resolve-Path -LiteralPath (Join-Path $CorrectnessDirectory 'run.json')).Path
 $gate=Get-Content -LiteralPath $gatePath -Raw -Encoding UTF8|ConvertFrom-Json
 $required=@('direct-sparse-sweep','direct-sparse-retry','candidate-sparse-sweep','candidate-sparse-retry','baseline-sparse-sweep','baseline-sparse-retry')
 $ids=@($gate.runs|Where-Object {$_.exit -eq 0 -and $_.status -eq 'passed'}|ForEach-Object {$_.id})
 $state['dailyAvformat']=(Get-FileHash (Join-Path $DepsPrefix 'bin/avformat-63.dll')).Hash
 if($gate.status -ne 'passed' -or $ids.Count -ne $required.Count -or
    @(Compare-Object $required $ids).Count -ne 0 -or $gate.session -ne $sessionId -or $gate.protocol -ne 2 -or
    $gate.inputs.sparse -ne $state.inputs['sparse.mkv'] -or $gate.exe -ne $state.exe -or (Get-FileHash $DailyExe).Hash -ne $state.exe -or
    $gate.dailyModule -ne $state.modules.baseline -or $gate.fallbackModule -ne $state.modules.candidate -or
    $gate.dailyAvformat -ne $state.dailyAvformat -or $gate.fallbackAvformat -ne $state.avformat -or
    $gate.sdlObserver -ne $state.modules.sdlObserver){throw 'Complete matching SimpleBlock, BlockGroup and daily correctness runs before timing'}
 $state['correctnessReport']=$gatePath
 $state['correctnessSha256']=(Get-FileHash $gatePath).Hash
}
New-Item -ItemType Directory -Path $out|Out-Null
function Save { $state|ConvertTo-Json -Depth 7|Set-Content -Encoding UTF8 -LiteralPath (Join-Path $out 'run.json') }
function Invoke-Trial([string]$Arm,[string]$Mode,[string]$Pass){
 $null=Test-Desktop
 if($Arm -eq 'baseline'){$env:LOCALCUT_PREVIEW_PCM_INDEX='0'}else{[Environment]::SetEnvironmentVariable('LOCALCUT_PREVIEW_PCM_INDEX',$null,'Process')}
 $env:MLT_REPOSITORY=Join-Path $root $Arm
 if($Mode -in @('gap','fallback','path')){$env:FRAMERAI_HEADER_TRACE='1'}else{[Environment]::SetEnvironmentVariable('FRAMERAI_HEADER_TRACE',$null,'Process')}
 $id=$Pass+'-'+$Arm+'-'+$Mode
 $report=Join-Path $out ($id+'.json')
 $params=@($Mode,$Arm,$continuous,$sparseFile,$continuousRef,$sparseRef,$short,$report)
 $quoted=@($params|ForEach-Object {if($_.Contains('"')){throw 'Quote in argument'};'"'+$_+'"'})
 $trialExe=if($Arm -eq 'baseline' -and $DailyExe){$DailyExe}else{$exe}
 $p=Start-Process $trialExe -WorkingDirectory $ProjectRoot -ArgumentList $quoted -NoNewWindow -PassThru -RedirectStandardOutput (Join-Path $out ($id+'.out')) -RedirectStandardError (Join-Path $out ($id+'.err'))
 try {
  [void]$p.Handle
  if(!$p.WaitForExit(150000)){$p.Kill();$p.WaitForExit();throw "$id timed out"}
  $p.WaitForExit()
  $code=$p.ExitCode
 }finally{$p.Dispose()}
 $r=Get-Content -LiteralPath $report -Raw -Encoding UTF8|ConvertFrom-Json
 $state.runs+=@{id=$id;arm=$Arm;mode=$Mode;pass=$Pass;code=$code;status=$r.status}
 Save
 Write-Output "$id $($r.status) $code"
 if($code -eq 1 -or $code -eq 2){Get-Content -LiteralPath (Join-Path $out ($id+'.err')) -Tail 2}
 if($r.status -in @('passed','pcm-mismatch')){
  if([IO.Path]::GetFullPath($r.avPlugin) -ne (Join-Path $env:MLT_REPOSITORY 'mltavformat.dll') -or
     [IO.Path]::GetFullPath($r.sdlPlugin) -ne (Join-Path $env:MLT_REPOSITORY 'mltsdl2.dll') -or
     ($Arm -eq 'baseline' -and $DailyExe -and (Get-FileHash $r.avformat).Hash -ne $state.dailyAvformat) -or
     (($Arm -ne 'baseline' -or !$DailyExe) -and [IO.Path]::GetFullPath($r.avformat) -ne $dll)){throw 'Unexpected loaded module'}
 }
 if($DailyExe -and ($code -ne 0 -or $r.status -ne 'passed')){throw "$id failed daily-runtime comparison"}
}
try{
 Save
 if($DailyExe){foreach($arm in @('baseline','candidate')){Invoke-Trial $arm 'path' 'check1'}}
 if($Run -eq 'pilot'){
  foreach($mode in @('windows','timing','gap','fallback')){
   foreach($arm in @('candidate','baseline')){Invoke-Trial $arm $mode 'pilot'}
  }
 }else{
  foreach($pass in @('warmup','round1','round2','round3')){
   $arms=if($pass -eq 'round2'){@('candidate','baseline')}else{@('baseline','candidate')}
   if($ReverseOrder){[array]::Reverse($arms)}
   foreach($arm in $arms){Invoke-Trial $arm 'timing' $pass}
  }
  foreach($mode in @('windows','fallback','gap')){
   $repeat=if($mode -eq 'gap'){3}else{1}
   for($i=1;$i -le $repeat;$i++){foreach($arm in @('baseline','candidate')){Invoke-Trial $arm $mode ('check'+$i)}}
  }
 }
 $fail=@($state.runs|Where-Object {$_.code -ne 0})
 $state.status=if($fail.Count){'completed-with-failures'}else{'passed'}
 Save
 if(@($fail|Where-Object {$_.arm -eq 'candidate' -or $_.code -ne 3}).Count){throw 'See individual failed trials'}
}catch{ $state.status='failed'; $state['error']=$_.Exception.Message; throw }
finally{ $state['ended']=[DateTimeOffset]::Now.ToString('o'); Save }
