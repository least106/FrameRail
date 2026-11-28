# Model an abruptly terminated worker. All records are temporary and the scheduler
# and WTS observations are local functions; this test cannot launch a desktop job.
$ErrorActionPreference = 'Stop'
$runner = Split-Path -Parent $PSScriptRoot
. "$runner\Common.ps1"
. "$runner\Session.ps1"

$root = Join-Path ([IO.Path]::GetTempPath()) ('rdp-status-' + [guid]::NewGuid().ToString('N'))
$sender = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$other = 'S-1-5-21-100-200-300-1099'
$targetSession = 73
$snapshot = 'a' * 64
$groups = 0

function Require([bool]$Value,[string]$Message) { if (!$Value) { throw $Message } }
function Check([string]$Name,[scriptblock]$Action) { & $Action; $script:groups++; "PASS $Name" }
function Expect-Rejection([scriptblock]$Action) {
    try { $null = & $Action } catch { return }
    throw 'An unbound record was accepted.'
}
function Get-RdpTask { throw 'Unexpected access to the actual task scheduler.' }
function Test-RdpInstanceRunning($Config,[guid]$Instance) {
    Require ($Instance -eq $script:expectedInstance) 'The scheduler was queried for a different instance.'
    $script:queries++
    if ($script:onQuery) { & $script:onQuery }
    return $script:instanceRunning
}
function Get-IsolatedTestSessions { return $script:sessionRows }

function New-StatusFixture([switch]$Dedicated,[switch]$Queued) {
    $id = [guid]::NewGuid().ToString('N')
    $base = Join-Path $root $id
    $target = if ($Dedicated) { $other } else { $sender }
    $config = [pscustomobject]@{stateRoot=$base;targetSid=$target;submitterSids=@($sender);taskName='Unused'}
    $inbox = Join-Path $base "inbox\$sender"
    $jobDir = Join-Path $base "jobs\$id"
    $deskDir = Join-Path $base 'desktops'
    foreach ($path in $inbox,$jobDir,$deskDir) { [void][IO.Directory]::CreateDirectory($path) }
    $time = [DateTimeOffset]::UtcNow.ToString('o')
    $request = [pscustomobject]@{version=1;id=$id;mode='run';originSessionId=1;targetSessionId=$targetSession;
        targetUserSid=$target;targetAccount='TESTPC\tester';project='sample';suite='smoke';snapshot=$snapshot;
        requestedAt=$time;allowCurrent=$false;overrides=[pscustomobject]@{}}
    $started = [pscustomobject]@{id=$id;state='running';exitCode=$null;error=$null;reason=$null;session=$targetSession;
        userSid=$target;account=$request.targetAccount;submitterSid=$sender;mode='run';originSessionId=1;
        project='sample';suite='smoke';snapshot=$snapshot;requestedAt=$time;started=$time;finished=$null;
        inputDesktop='Default';protocol=2;station='RDP-Tcp#23';processExitCode=$null;probeExitCode=$null;
        declaredArtifacts=@('note.txt','absent.txt');artifacts=@()}
    $dispatchPath = Join-Path $inbox "$id.dispatch.json"
    $script:expectedInstance = [guid]::NewGuid()
    $dispatch = [pscustomobject]@{time=$time;instance=$expectedInstance.ToString('B');error=$null}
    Write-RdpJson (Join-Path $inbox "$id.json") $request
    Write-RdpJson $dispatchPath $dispatch
    if (!$Queued) {
        [IO.File]::WriteAllText((Join-Path $deskDir "$targetSession.lock"),$id)
        [IO.File]::WriteAllText((Join-Path $jobDir 'claimed'),'')
        [void][IO.Directory]::CreateDirectory((Join-Path $jobDir 'output'))
        [IO.File]::WriteAllText((Join-Path $jobDir 'output\note.txt'),'partial')
        Write-RdpJson (Join-Path $jobDir 'started.json') $started
    }
    $script:queries = 0
    $script:instanceRunning = $false
    $script:onQuery = $null
    $script:sessionRows = @([pscustomobject]@{Id=$targetSession;State=0;Protocol=2;UserSid=$target;
        Account=$request.targetAccount;UserName='tester';Error=''})
    return [pscustomobject]@{Config=$config;Inbox=$inbox;Dir=$jobDir;Request=$request;Started=$started;
        StartPath=(Join-Path $jobDir 'started.json');ResultPath=(Join-Path $jobDir 'result.json');
        ReceiptPath=(Join-Path $inbox "$id.recovered.json")}
}
function Status($Fixture) {
    Get-RdpStatus -Config $Fixture.Config -Request $Fixture.Request -Inbox $Fixture.Inbox -SubmitterSid $sender
}
function Check-Recovered($Fixture,$Result,[string]$Reason) {
    Require ($Result.state -ceq 'environmentFailed' -and $Result.exitCode -eq 1 -and
        $Result.reason -ceq $Reason -and $Result.recoverySource -ceq 'scheduler-status') 'Missing recovery classification.'
    Require ($Result.id -ceq $Fixture.Request.id -and $Result.userSid -ceq $Fixture.Config.targetSid -and
        $Result.session -eq $targetSession -and $Result.submitterSid -ceq $sender -and
        $Result.project -ceq $Fixture.Request.project -and $Result.suite -ceq $Fixture.Request.suite -and
        $Result.snapshot -ceq $Fixture.Request.snapshot -and $Result.started -eq $Fixture.Started.started -and
        $null -ne $Result.finished) 'Recovery lost its protected start binding.'
    Require ($null -eq $Result.processExitCode -and $null -eq $Result.probeExitCode) 'Recovery inferred a child exit code.'
    $notes = @($Result.artifacts | Where-Object { $_.path -ceq 'note.txt' -and $_.present -and $_.bytes -eq 7 })
    Require ($notes.Count -eq 1) 'Recovery lost the partial output file.'
}
function Write-WorkerResult($Fixture) {
    $result = Read-RdpJson $Fixture.StartPath
    $result.state = 'testFailed'
    $result.exitCode = 27
    $result.processExitCode = 27
    $result.finished = [DateTimeOffset]::UtcNow.ToString('o')
    Write-RdpJson $Fixture.ResultPath $result
}

try {
    Check 'queued startup grace and live scheduled instances stay pending' {
        $f = New-StatusFixture -Queued
        $running = Status $f
        Require ($running.state -ceq 'queued' -and $queries -eq 0 -and ![IO.File]::Exists($f.ResultPath)) 'Grace period was ignored.'
        $f = New-StatusFixture
        $script:instanceRunning = $true
        $running = Status $f
        Require ($running.state -ceq 'running' -and $queries -eq 1 -and ![IO.File]::Exists($f.ResultPath)) 'A live worker was recovered.'
        $script:instanceRunning = $false
        $claimed = [IO.File]::Open((Join-Path $f.Dir 'claimed'),'Open','ReadWrite','None')
        try {
            $running = Status $f
            Require ($running.state -ceq 'running' -and ![IO.File]::Exists($f.ResultPath)) 'A worker still holding its claim was recovered.'
        } finally { $claimed.Dispose() }
    }
    Check 'lost same-account instance publishes once for each WTS observation' {
        foreach ($reason in @('removed','disconnected','workerStopped')) {
            $f = New-StatusFixture
            if ($reason -eq 'removed') { $script:sessionRows = @() }
            if ($reason -eq 'disconnected') { $script:sessionRows[0].State = 4 }
            if ($reason -eq 'removed') {
                # Deployed workers predating declaredArtifacts recorded only the output directory.
                $f.Started.PSObject.Properties.Remove('declaredArtifacts')
                [IO.File]::WriteAllText($f.StartPath,(ConvertTo-Json $f.Started))
            }
            $first = Status $f
            Check-Recovered $f $first $reason
            Require ([IO.File]::Exists($f.ResultPath) -and ![IO.File]::Exists($f.ReceiptPath)) 'Wrong same-account recovery destination.'
            $bytes = [IO.File]::ReadAllText($f.ResultPath)
            $again = Status $f
            Require ($again.finished -eq $first.finished -and $again.reason -ceq $reason -and
                [IO.File]::ReadAllText($f.ResultPath) -ceq $bytes) 'Repeated status rewrote the result.'
        }
    }
    Check 'a disconnected WTS row belonging to a new user means the bound session is gone' {
        $f = New-StatusFixture
        $script:sessionRows[0].State = 4
        $script:sessionRows[0].UserSid = $other
        $script:sessionRows[0].Account = 'TESTPC\newuser'
        $script:sessionRows[0].UserName = 'newuser'
        Check-Recovered $f (Status $f) 'removed'
    }
    Check 'a legacy worker with an open desktop lock cannot be recovered until release' {
        $f = New-StatusFixture
        $f.Started.PSObject.Properties.Remove('declaredArtifacts')
        [IO.File]::WriteAllText($f.StartPath,(ConvertTo-Json $f.Started))
        $script:sessionRows = @()
        $lockFile = Join-Path $f.Config.stateRoot "desktops\$targetSession.lock"
        $lock = [IO.File]::Open($lockFile,'Open','ReadWrite','None')
        try {
            $waiting = Status $f
            Require ($waiting.state -ceq 'running' -and $null -eq $waiting.exitCode -and
                ![IO.File]::Exists($f.ResultPath)) 'Legacy worker was declared stopped while still holding its lock.'
        } finally { $lock.Dispose() }
        Check-Recovered $f (Status $f) 'removed'
    }
    Check 'different submitter persists only its own failure receipt' {
        $f = New-StatusFixture -Dedicated
        $script:sessionRows = @()
        $first = Status $f
        Check-Recovered $f $first 'removed'
        Require ([IO.File]::Exists($f.ReceiptPath) -and ![IO.File]::Exists($f.ResultPath)) 'Read-only submitter published a worker result.'
        $again = Status $f
        Require ($again.finished -eq $first.finished -and $again.reason -ceq $first.reason) 'Inbox recovery changed between reads.'
        Write-WorkerResult $f
        $official = Status $f
        Require ($official.state -ceq 'testFailed' -and $official.exitCode -eq 27) 'Inbox receipt masked the worker result.'
    }
    Check 'start record must match all submitted identity and suite fields' {
        foreach ($field in 'id','session','originSessionId','userSid','submitterSid','account','project','mode','suite','snapshot') {
            $f = New-StatusFixture
            $f.Started.$field = if ($field -in 'session','originSessionId') { 900 } else { 'wrong' }
            [IO.File]::WriteAllText($f.StartPath,(ConvertTo-Json $f.Started))
            Expect-Rejection { Status $f }
            Require (![IO.File]::Exists($f.ResultPath) -and ![IO.File]::Exists($f.ReceiptPath)) "Published an unbound $field."
        }
    }
    Check 'an inbox receipt cannot turn a lost worker into a pass' {
        $f = New-StatusFixture -Dedicated
        $forged = Read-RdpJson $f.StartPath
        $forged.state = 'passed'
        $forged.exitCode = 0
        $forged.finished = [DateTimeOffset]::UtcNow.ToString('o')
        Write-RdpJson $f.ReceiptPath $forged
        $observed = $null
        try { $observed = Status $f } catch { }
        Require ($null -eq $observed -or ($observed.state -ceq 'environmentFailed' -and $observed.exitCode -ne 0)) 'Trusted an inbox pass.'
        Require (![IO.File]::Exists($f.ResultPath)) 'Forged receipt became an official result.'
    }
    Check 'worker publication during instance lookup wins the race' {
        $f = New-StatusFixture
        $script:onQuery = { Write-WorkerResult $f }
        $observed = Status $f
        Require ($queries -eq 1 -and $observed.state -ceq 'testFailed' -and $observed.exitCode -eq 27 -and
            (Read-RdpJson $f.ResultPath).processExitCode -eq 27) 'Concurrent worker result was overwritten.'
    }
    "$groups status recovery test groups passed."
} finally {
    $owned = [IO.Path]::GetFullPath($root)
    $temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    if ([IO.Path]::GetDirectoryName($owned) -ieq $temp -and [IO.Path]::GetFileName($owned) -match '^rdp-status-[0-9a-f]{32}$' -and
        [IO.Directory]::Exists($owned)) { Remove-Item -LiteralPath $owned -Recurse -Force }
}
