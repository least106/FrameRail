# Exercise an installed runner with the registered tests/recovery project.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $InstallRoot,
    [Parameter(Mandatory)][ValidateRange(1,2147483647)][int] $SessionId,
    [string] $OutputDirectory = (Join-Path $PWD '.deps/rdp-test-runner')
)
. "$PSScriptRoot\RecoveryTestSupport.ps1"
$auditDir = [IO.Directory]::CreateDirectory((Join-Path $OutputDirectory ('recovery-' + [guid]::NewGuid().ToString('N')))).FullName

try {
    $hold = Submit-Recovery 'hold' 1
    Require ($hold.Code -eq 3) "Expected a wait timeout, got CLI exit $($hold.Code)"
    $id = $hold.Value.id
    $childRecord = Wait-RecoveryOrphan $id

    $other = Submit-Recovery 'fail' 0
    $busy = Wait-RecoveryTerminal $other.Value.id
    Check-Result $busy 'fail' 'environmentFailed' 1
    Require ($busy.reason -ceq 'busy' -and $null -eq $busy.processExitCode) 'Second job was not rejected before launch'
    $null = Invoke-RecoveryCli @('cancel',$id)
    $cancel = Wait-RecoveryTerminal $id
    Check-Result $cancel 'hold' 'cancelled' 125
    Require ($null -ne $cancel.processExitCode -and $cancel.processExitCode -eq 0) 'Cancellation lost the already-exited root status'
    Assert-Artifact $cancel 'child.json'
    Require (!(Test-RecordedProcess $childRecord)) 'Cancelled descendant is still alive'

    $retry = Submit-Recovery 'hold' 0 @('--set','behavior=finish')
    $passed = Wait-RecoveryTerminal $retry.Value.id
    Check-Result $passed 'hold' 'passed' 0
    Assert-Artifact $passed 'parent.json'
    Assert-Artifact $passed 'child.json'
    Require ((Read-Record $passed.id 'child.json').behavior -ceq 'child-finish') 'Rerun did not execute its own descendant'

    $timed = Submit-Recovery 'limit' 0
    $timeout = Wait-RecoveryTerminal $timed.Value.id
    Check-Result $timeout 'limit' 'timedOut' 124
    Require ($null -ne $timeout.processExitCode -and $timeout.processExitCode -eq 0) 'Timeout lost the already-exited root status'
    Assert-Artifact $timeout 'child.json'
    Require (!(Test-RecordedProcess (Read-Record $timeout.id 'child.json'))) 'Timed-out descendant is still alive'

    $submitted = Submit-Recovery 'fail' 0
    $failed = Wait-RecoveryTerminal $submitted.Value.id
    Check-Result $failed 'fail' 'testFailed' 23
    Require ($failed.processExitCode -eq 23) 'Failed suite lost its native exit code'
    Assert-Artifact $failed 'failure.json'
    $null = Read-Record $failed.id 'failure.json'
    foreach ($log in @('stdout','stderr')) {
        $tag = if ($log -ceq 'stdout') { 'out' } else { 'err' }
        $content = [IO.File]::ReadAllText((Join-Path (Get-JobDirectory $failed.id) "$log.txt"))
        Require ($content.Trim() -ceq "$tag $($failed.id)") "Wrong $log file for failed job"
    }
    Write-Output "PASS wait timeout/reconnect, busy, cancellation, orphan cleanup, rerun, runtime limit, failure artifacts and logs. $auditDir"
} finally {
    foreach ($unfinished in @($owned)) {
        try {
            $null = Invoke-RecoveryCli @('cancel',$unfinished)
            $null = Wait-RecoveryTerminal $unfinished
        } catch { Write-Warning "Cleanup for $unfinished needs inspection: $($_.Exception.Message)" }
    }
    [IO.File]::WriteAllText((Join-Path $auditDir 'results.json'), (ConvertTo-Json -InputObject $audit.ToArray() -Depth 8))
}
