# Run from the dispatching desktop. The operator locks/disconnects and restores the RDP session.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Arm','Check','Restored')][string] $Action,
    [Parameter(Mandatory)][string] $InstallRoot,
    [int] $SessionId,
    [ValidatePattern('^[0-9a-f]{32}$')][string] $JobId,
    [ValidateSet('Lock','Disconnect')][string] $Expected,
    [string] $OutputDirectory = (Join-Path $PWD '.deps/rdp-test-runner')
)
. "$PSScriptRoot\RecoveryTestSupport.ps1"

function Get-AuditFolder([string] $Id) { Join-Path $OutputDirectory "desktop-loss\$Id" }
function Save-Evidence([string] $File, $Evidence) {
    $json = $Evidence | ConvertTo-Json -Depth 10
    $temporary = Join-Path ([IO.Path]::GetDirectoryName($File)) ([guid]::NewGuid().ToString('N') + '.tmp')
    [IO.File]::WriteAllText($temporary, $json, [Text.UTF8Encoding]::new($false))
    try {
        # Keep the first successful observation for repeat Check calls.
        if (![IO.File]::Exists($File)) { [IO.File]::Move($temporary, $File) }
    } finally { if ([IO.File]::Exists($temporary)) { [IO.File]::Delete($temporary) } }
    $json
}

function Get-DesktopObservation($ArmEvidence) {
    $key = $ArmEvidence.id
    $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $path = Join-Path $config.stateRoot "inbox\$sid\$key.dispatch.json"
    $dispatch = [IO.File]::ReadAllText($path) | ConvertFrom-Json
    Require-RdpFields $dispatch @('instance') 'Task Scheduler dispatch receipt'
    Require ([bool]$dispatch.instance) 'Missing dispatched task instance GUID.'
    $service = New-Object -ComObject Schedule.Service
    $service.Connect()
    $task = $service.GetFolder('\').GetTask($config.taskName)
    $active = @($task.GetInstances(0) | ForEach-Object { [string]$_.InstanceGuid })
    $rows = @((Invoke-RecoveryCli @('sessions')).Value)
    Require ($rows.Count -gt 0) 'WTS enumeration returned no session records.'
    $processes = @(foreach ($record in @($ArmEvidence.parent,$ArmEvidence.child)) {
        [pscustomobject]@{processId=$record.processId;processStartUtc=$record.processStartUtc;sameInstanceAlive=(Test-RecordedProcess $record)}
    })
    [pscustomobject]@{id=$key;sampledAt=[DateTime]::UtcNow.ToString('o');session=$ArmEvidence.session;sessions=$rows
        targetPresent=(@($rows | Where-Object id -eq $ArmEvidence.session).Count -gt 0);taskName=$config.taskName
        instance=$dispatch.instance;activeInstances=$active;instancePresent=($active -contains $dispatch.instance);processes=$processes}
}

if ($Action -eq 'Arm') {
    Require ($SessionId -gt 0 -and !$JobId) 'Arm requires -SessionId and allocates its own job ID.'
    $reply = Submit-Recovery 'manual-hold' 0
    $id = $reply.Value.id
    try {
        $childRecord = Wait-RecoveryOrphan $id
        $status = (Invoke-RecoveryCli @('status',$id)).Value
        Require ($status.state -ceq 'running') 'Job stopped during arming.'
        $dir = [IO.Directory]::CreateDirectory((Get-AuditFolder $id)).FullName
        Save-Evidence (Join-Path $dir 'arm.json') ([ordered]@{action='armed';id=$id;session=$SessionId
            targetSid=$config.targetSid;stateRoot=$config.stateRoot;readyAt=[DateTime]::UtcNow.ToString('o')
            child=$childRecord;parent=(Read-Record $id 'parent.json');jobDirectory=(Get-JobDirectory $id)})
    } catch {
        $null = Invoke-RecoveryCli @('cancel',$id)
        throw
    }
    return
}

Require ([bool]$JobId) "$Action requires -JobId from Arm."
$dir = Get-AuditFolder $JobId
$arm = [IO.File]::ReadAllText((Join-Path $dir 'arm.json')) | ConvertFrom-Json
Require-RdpFields $arm @('id','stateRoot','targetSid','session','parent','child','readyAt') 'Arm evidence'
Require ($arm.id -ceq $JobId -and $arm.stateRoot -eq $config.stateRoot -and $arm.targetSid -eq $config.targetSid) 'Arm evidence belongs to a different installation or job.'
$newSession = $SessionId
$SessionId = [int]$arm.session

if ($Action -eq 'Check') {
    Require (!$newSession -or $newSession -eq $SessionId) 'Check must inspect the originally armed session.'
    # Preserve the first WTS sample before status polling or reconnection can change it.
    $samplePath = Join-Path $dir 'first-session-loss.json'
    $sample = Get-DesktopObservation $arm
    $rows = @($sample.sessions | Where-Object id -eq $SessionId)
    if (!$sample.targetPresent -or ($rows.Count -eq 1 -and $rows[0].state -eq 4)) { $null = Save-Evidence $samplePath $sample }
    $result = Wait-RecoveryTerminal $JobId
    Check-Result $result 'manual-hold' 'environmentFailed' 1
    $fromScheduler = $result.PSObject.Properties['recoverySource'] -and $result.recoverySource -ceq 'scheduler-status'
    $started = [IO.File]::ReadAllText((Join-Path (Get-JobDirectory $JobId) 'started.json')) | ConvertFrom-Json
    Require-RdpFields $started @('state','id','session','userSid','project','suite','snapshot','inputDesktop','protocol') 'worker start record'
    Require ($started.state -ceq 'running' -and $started.inputDesktop -ceq 'Default' -and $started.protocol -eq 2) 'Job never reached the unlocked RDP worker.'
    foreach ($field in @('id','session','userSid','project','suite','snapshot')) {
        Require ($started.$field -ceq $result.$field) "Worker and terminal receipt disagree on $field."
    }
    Assert-Artifact $result 'parent.json'
    Assert-Artifact $result 'child.json'
    $child = Read-Record $JobId 'child.json'
    $parent = Read-Record $JobId 'parent.json'
    Require ($parent.processId -eq $arm.parent.processId -and $parent.processStartUtc -eq $arm.parent.processStartUtc) 'Parent identity changed.'
    Require ($child.processId -eq $arm.child.processId -and $child.processStartUtc -eq $arm.child.processStartUtc) 'Child identity changed.'
    Require (!(Test-RecordedProcess $child)) 'Original child is still alive after publishing the result.'
    $sample = Get-DesktopObservation $arm
    $rows = @($sample.sessions | Where-Object id -eq $SessionId)
    if (!$sample.targetPresent -or ($rows.Count -eq 1 -and $rows[0].state -eq 4)) { $null = Save-Evidence $samplePath $sample }
    $firstLoss = $null
    if ([IO.File]::Exists($samplePath)) {
        $firstLoss = [IO.File]::ReadAllText($samplePath) | ConvertFrom-Json
        Require-RdpFields $firstLoss @('id','sampledAt','session','targetPresent','taskName','instance','sessions') 'WTS loss sample'
        Require ($firstLoss.id -ceq $JobId -and $firstLoss.session -eq $SessionId -and
            $firstLoss.taskName -ceq $config.taskName -and $firstLoss.instance -eq $sample.instance -and
            [DateTimeOffset]::Parse($firstLoss.sampledAt) -ge [DateTimeOffset]::Parse($arm.readyAt)) 'WTS loss sample does not match the armed job.'
        $rows = @($firstLoss.sessions | Where-Object id -eq $SessionId)
        Require (@($firstLoss.sessions).Count -gt 0 -and $firstLoss.targetPresent -eq ($rows.Count -gt 0) -and
            ($rows.Count -eq 0 -or ($rows.Count -eq 1 -and $rows[0].state -eq 4))) 'Saved WTS sample does not show desktop loss.'
    }
    if ($fromScheduler) {
        Require-RdpFields $result @('finishTimeSource') 'Task Scheduler recovery receipt'
        Require ($result.reason -cin @('removed','disconnected','workerStopped') -and
            $result.finishTimeSource -ceq 'observation' -and $null -eq $result.processExitCode) 'Expected scheduler observation with unknown process exit code.'
        Require ($null -ne $firstLoss -and !$sample.instancePresent) 'Missing WTS loss sample or the dispatched worker instance is still active.'
    } else {
        Require ($null -ne $result.processExitCode -and $result.processExitCode -eq 0) 'Missing original root exit code in worker result.'
        $guardRejected = $result.error -match 'Cannot open the input desktop|Input desktop is .*Unlock the target RDP desktop|No eligible active RDP session'
        Require ($guardRejected) "Worker reported a different failure: $($result.error)"
    }
    $reportedInputLoss = $result.error -match 'Cannot open the input desktop|Input desktop is .*Unlock the target RDP desktop'
    $wtsObservation = if ($firstLoss -and !$firstLoss.targetPresent) { 'WtsSessionRemoved' }
        elseif ($firstLoss -or $result.error -match "No eligible active RDP session.*\bid=$SessionId state=4\b") { 'WtsDisconnected' }
        else { $null }
    $observed = if ($reportedInputLoss) { 'InputDesktopUnavailable' } elseif ($wtsObservation) { $wtsObservation }
        else { throw "No matching desktop-loss evidence in WTS or worker error: $($result.error)" }
    if ($Expected) {
        $meetsExpectation = if ($Expected -eq 'Disconnect') { [bool]$wtsObservation } else { $reportedInputLoss }
        Require $meetsExpectation "Expected $Expected, observed $observed. Worker: $($result.error)"
    }
    Save-Evidence (Join-Path $dir 'check.json') ([ordered]@{action='checked';id=$JobId;observed=$observed
        checkedAt=[DateTime]::UtcNow.ToString('o');session=$SessionId;wtsObservation=$wtsObservation;firstLoss=$firstLoss;latestSample=$sample
        childExited=$true;child=$child;result=$result})
    return
}

$check = [IO.File]::ReadAllText((Join-Path $dir 'check.json')) | ConvertFrom-Json
Require ($check.id -ceq $JobId -and $check.childExited -and $check.result.state -ceq 'environmentFailed') 'A successful Check is required before Restored.'
if ($newSession) { $SessionId = $newSession }
$rerun = Submit-Recovery 'manual-hold' 0 @('--set','behavior=finish')
$restored = Wait-RecoveryTerminal $rerun.Value.id
Check-Result $restored 'manual-hold' 'passed' 0
Require ($restored.snapshot -ceq $check.result.snapshot -and $restored.processExitCode -eq 0) 'Restored run used a different snapshot or exit code.'
Assert-Artifact $restored 'parent.json'
Assert-Artifact $restored 'child.json'
$child = Read-Record $restored.id 'child.json'
Require ($child.behavior -ceq 'child-finish' -and !(Test-RecordedProcess $child)) 'Restored child did not finish.'
Save-Evidence (Join-Path $dir ("restored-" + $restored.id + ".json")) ([ordered]@{action='restored';id=$JobId
    restoredId=$restored.id;session=$SessionId;result=$restored;child=$child})
