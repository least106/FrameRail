# No GUI, audio, scheduled task or real session mutation. The only child is the silent fixture below.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$runner = Split-Path $PSScriptRoot -Parent
. "$runner\Common.ps1"
. "$runner\Session.ps1"
. "$runner\WorkerSupport.ps1"
function Require($Condition, [string]$Message) { if (!$Condition) { throw $Message } }
function Reject([scriptblock]$Action, [string]$Match) {
    try { $null = & $Action } catch {
        if ($_.Exception.Message -like $Match) { return }
        throw
    }
    throw "Expected a rejection matching $Match"
}
$checks = 0
function Check([string]$Name, [scriptblock]$Test) { & $Test; $script:checks++; Write-Output "PASS $Name" }
$root = Join-Path ([IO.Path]::GetTempPath()) ('rdp-worker-' + [guid]::NewGuid().ToString('N'))
$sid = 'S-1-5-21-100-200-300-1001'
$otherSid = 'S-1-5-21-100-200-300-1002'
$account = 'TESTPC\sample'
$config = [pscustomobject]@{stateRoot=$root; submitterSids=@($sid); targetSid=$sid}
$fixture = Join-Path $root 'fixture.ps1'
$clockSeconds = 12
$fixtureState = 'ok'
$allowCurrent = $false
$desktopName = 'Default'
$originId = 1
function Get-RdpExecutionIdentity { [pscustomobject]@{Session=7; UserSid=$sid; Account=$account; Elevated=$false} }
function Row([int]$Id=7, [int]$Protocol=2, [int]$State=0) {
    [pscustomobject]@{Id=$Id; Protocol=$Protocol; State=$State; Account=$account; UserName='sample'; UserSid=$sid; Error=''}
}
function Get-IsolatedTestSessions {
    $state = if ($script:job -and [IO.File]::Exists("$root\jobs\$script:job\output\disconnect")) { 4 } else { 0 }
    @(Row -Id 1 -Protocol 0; Row -State $state)
}
function Get-IsolatedConsoleSessionId { 1 }
function Get-RdpInputDesktop { $desktopName }
function Resolve-RdpSuite {
    param($Config, $Project, $Suite, $SubmitterSid, $Overrides)
    if ($Project -cne 'sample' -or $Suite -cne 'smoke' -or $SubmitterSid -ne $sid) { throw 'Unregistered test suite.' }
    [pscustomobject]@{Executable=(Get-RdpPowerShell); WorkingDirectory=$root; TimeoutSeconds=$clockSeconds
        Arguments=@('-NoProfile','-NonInteractive','-File',$fixture,$fixtureState,'{output}\test report.txt')
        Environment=@{FIXTURE_OUT='{output}'; FIXTURE_CANCEL="$root\inbox\$sid\$script:job.cancel"}; Artifacts=@('report.txt')
        Snapshot='v1'; AllowCurrent=$allowCurrent; DesktopProbe=$false}
}
function New-Submission([hashtable]$Change=@{}) {
    $script:job = [guid]::NewGuid().ToString('N')
    $request = @{version=1; id=$script:job; mode='run'; originSessionId=$originId; targetSessionId=7
        targetUserSid=$sid; targetAccount=$account; allowCurrent=$false; project='sample'; suite='smoke'; snapshot='v1'; overrides=@{}
        requestedAt=[DateTimeOffset]::UtcNow.ToString('o')}
    foreach ($key in $Change.Keys) { $request[$key] = $Change[$key] }
    Write-RdpJson -Path "$root\inbox\$sid\$script:job.json" -Value $request
}
function Run-Submitted([string]$State) {
    $code = Invoke-RdpWorker $config $script:job
    $result = Read-RdpJson "$root\jobs\$script:job\result.json"
    Require ($code -eq $result.exitCode -and $result.state -ceq $State) "Expected $State, got $($result | ConvertTo-Json -Compress)"
    Require ($result.id -eq $script:job -and $result.session -eq 7 -and $result.userSid -eq $sid) 'Result binding lost.'
    return $result
}
try {
    foreach ($dir in @("inbox\$sid", 'jobs', 'desktops')) { [void][IO.Directory]::CreateDirectory((Join-Path $root $dir)) }
    @'
param([string]$Mode,[string]$ReportPath)
$ErrorActionPreference = 'Stop'
if ($env:FIXTURE_OUT -ne $env:RDP_TEST_OUTPUT -or $env:RDP_TEST_SESSION_ID -ne '7') { exit 13 }
if ($ReportPath -ne (Join-Path $env:RDP_TEST_OUTPUT 'test report.txt')) { exit 14 }
[Console]::WriteLine("stdout $env:RDP_TEST_JOB_ID")
[Console]::Error.WriteLine("stderr $env:RDP_TEST_JOB_ID")
if ($Mode -ne 'missing') {
    [IO.File]::WriteAllText((Join-Path $env:RDP_TEST_OUTPUT 'report.txt'), $env:RDP_TEST_JOB_ID)
}
switch ($Mode) {
    fail { exit 19 }
    cancel { [IO.File]::WriteAllText($env:FIXTURE_CANCEL,''); Start-Sleep 20 }
    disconnect { [IO.File]::WriteAllText((Join-Path $env:RDP_TEST_OUTPUT 'disconnect'),''); Start-Sleep 20 }
    hang { Start-Sleep 20 }
}
exit 0
'@ | Set-Content -Encoding UTF8 -LiteralPath $fixture
    Check 'selector handles several RDP sessions, same account, console, disconnected and explicit current' {
        $rows = @((Row 1 0),(Row 7),(Row 8),(Row 9 2 4),(Row 0))
        Require ((Select-IsolatedTestSession $rows 7 1).Id -eq 8) 'Wrong unique RDP desktop.'
        Reject { Select-IsolatedTestSession $rows 1 1 -User $sid } '*7*8*'
        Reject { Select-IsolatedTestSession $rows 7 1 -SessionId 7 } '*No eligible*'
        Require ((Select-IsolatedTestSession $rows 7 1 -SessionId 7 -AllowCurrent).Id -eq 7) 'Explicit RDP selection failed.'
        foreach ($bad in @(0,1,9)) { Reject { Select-IsolatedTestSession $rows 7 1 -SessionId $bad -AllowCurrent } '*No eligible*' }
    }
    Check 'invalid job nonce never affects the filesystem' { Reject { Invoke-RdpWorker $config '..\bad' } '*nonce*' }
    Check 'ID mismatch, wrong target, wrong SID, wrong origin and locked desktop refuse before launch' {
        foreach ($overrides in @(@{id='wrong'},@{targetSessionId=3},@{targetUserSid=$otherSid},@{originSessionId=7})) {
            New-Submission $overrides; $r = Run-Submitted 'environmentFailed'
            Require ($r.error -and ![IO.File]::Exists("$root\jobs\$script:job\stdout.txt")) 'Invalid request ran a suite.'
        }
        $desktopName = 'Winlogon'
        New-Submission; $r = Run-Submitted 'environmentFailed'
        Require ($r.error -like '*Winlogon*' -and ![IO.File]::Exists("$root\jobs\$script:job\started.json")) 'Wrong locked-desktop behavior.'
    }
    Check 'probe and request replay' {
        New-Submission @{mode='probe';project=$null;suite=$null;snapshot=$null}
        $r = Run-Submitted 'passed'
        Require ($r.inputDesktop -eq 'Default' -and $null -eq $r.processExitCode) 'Bad probe result.'
        $original = [IO.File]::ReadAllText("$root\jobs\$script:job\result.json")
        Reject { Invoke-RdpWorker $config $script:job } '*claimed*'
        Require ($original -ceq [IO.File]::ReadAllText("$root\jobs\$script:job\result.json")) 'Replay changed a finished result.'
    }
    Check 'old snapshot and project exclusion of current session' {
        New-Submission @{snapshot='v0'}; $r = Run-Submitted 'environmentFailed'
        Require ($r.error -like '*snapshot differs*') 'Snapshot mismatch accepted.'
        New-Submission @{originSessionId=7;allowCurrent=$true}; $r = Run-Submitted 'environmentFailed'
        Require ($r.error -like '*separate dispatching*') 'Project current-session rule was ignored.'
        $allowCurrent = $true
        New-Submission @{originSessionId=7;allowCurrent=$true}; $r = Run-Submitted 'passed'
    }
    Check 'concurrent worker is busy and a subsequent submission can enter' {
        $lock = Enter-RdpDesktop $root 7
        try {
            New-Submission; $r = Run-Submitted 'environmentFailed'
            Require ($r.reason -eq 'busy') 'No busy reason recorded.'
        } finally { $lock.Dispose() }
        New-Submission; $r = Run-Submitted 'passed'
    }
    Check 'delayed task actions cannot turn overlapping submissions into queued tests' {
        New-Submission; $firstId = $script:job
        New-Submission; $secondId = $script:job
        New-Submission; $thirdId = $script:job
        $script:job = $firstId
        $r = Run-Submitted 'passed'
        foreach ($delayed in @($secondId,$thirdId)) {
            $script:job = $delayed
            $r = Run-Submitted 'environmentFailed'
            Require ($r.reason -ceq 'busy' -and $null -eq $r.processExitCode -and
                ![IO.Directory]::Exists("$root\jobs\$delayed\output")) 'A delayed overlapping submission launched tests.'
            Require ([IO.File]::ReadAllText("$root\desktops\7.lock") -ceq $firstId) 'Rejected request replaced the desktop receipt.'
        }
        New-Submission; $r = Run-Submitted 'passed'
    }
    Check 'unfinished worker receipt and clock rollback allow an idle desktop to recover' {
        $lostId = [guid]::NewGuid().ToString('N')
        [IO.File]::WriteAllText("$root\desktops\7.lock",$lostId)
        New-Submission; $r = Run-Submitted 'passed'
        $previousPath = "$root\jobs\$script:job\result.json"
        $r.finished = [DateTimeOffset]::UtcNow.AddDays(1).ToString('o')
        [IO.File]::WriteAllText($previousPath, (ConvertTo-Json $r -Depth 8))
        New-Submission; $r = Run-Submitted 'passed'
    }
    Check 'next owner reconciles an abandoned start without treating observation time as occupancy' {
        New-Submission; $r = Run-Submitted 'passed'
        $lostId = $script:job
        $lostResult = "$root\jobs\$lostId\result.json"
        [IO.File]::Delete($lostResult)
        New-Submission; $r = Run-Submitted 'passed'
        $recovered = Read-RdpJson $lostResult
        Require ($recovered.id -ceq $lostId -and $recovered.state -ceq 'environmentFailed' -and
            $recovered.recoverySource -ceq 'worker-lock' -and $recovered.finishTimeSource -ceq 'observation' -and
            $null -eq $recovered.processExitCode -and $recovered.artifacts[0].present) 'Abandoned receipt was not reconstructed from its protected worker start.'
    }
    Check 'suite error retains code, both streams and run-owned evidence' {
        $fixtureState = 'fail'
        New-Submission; $r = Run-Submitted 'testFailed'
        Require ($r.processExitCode -eq 19 -and $r.exitCode -eq 19 -and $r.artifacts[0].present) 'Failure evidence lost.'
        foreach ($log in 'stdout','stderr') {
            Require ([IO.File]::ReadAllText("$root\jobs\$script:job\$log.txt").Contains("$log $script:job")) "Missing $log output."
        }
        Require ([IO.File]::ReadAllText("$root\jobs\$script:job\output\report.txt") -ceq $script:job) 'Wrong job artifact.'
    }
    Check 'missing declared artifact fails an otherwise successful process' {
        $fixtureState = 'missing'
        New-Submission; $r = Run-Submitted 'testFailed'
        Require (!$r.artifacts[0].present -and $r.processExitCode -eq 0) 'Missing artifact was ignored.'
    }
    Check 'cancellation and loss of the bound desktop stop a running child' {
        $fixtureState = 'cancel'
        New-Submission; $r = Run-Submitted 'cancelled'
        Require ($r.exitCode -eq 125 -and $r.processExitCode -eq 125 -and $r.artifacts[0].present) "Running cancellation evidence lost: $($r | ConvertTo-Json -Compress)"
        $fixtureState = 'disconnect'
        New-Submission; $r = Run-Submitted 'environmentFailed'
        Require ($r.error -like '*No eligible*' -and $r.processExitCode -eq 1 -and $r.artifacts[0].present) 'Lost desktop was ignored.'
    }
    Check 'runtime timeout then repeat same suite' {
        $clockSeconds = 1; $fixtureState = 'hang'
        New-Submission; $r = Run-Submitted 'timedOut'; Require ($r.exitCode -eq 124) 'Timeout code lost.'
        $clockSeconds = 12; $fixtureState = 'ok'
        New-Submission; $r = Run-Submitted 'passed'; Require ($r.artifacts[0].present) 'Retry lacked new evidence.'
    }
    Write-Output "$checks worker test groups passed."
} finally {
    $ownedPath = [IO.Path]::GetFullPath($root)
    $tempDirectory = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    if ([IO.Path]::GetDirectoryName($ownedPath) -ieq $tempDirectory -and
        [IO.Path]::GetFileName($ownedPath) -match '^rdp-worker-[0-9a-f]{32}$' -and [IO.Directory]::Exists($ownedPath)) {
        Remove-Item -LiteralPath $ownedPath -Recurse -Force
    }
}
