param(
    [Parameter(Mandatory)][string]$InstallRoot,
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9_-]{1,80}$')][string]$TaskName,
    [Parameter(Mandatory)][string]$TargetUser,
    [Parameter(Mandatory)][string[]]$Submitter
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Common.ps1"
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($InstallRoot).TrimEnd('\')
$parent = [IO.Path]::GetDirectoryName($root)
if ($root -notmatch '^[A-Za-z]:\\' -or -not [IO.Directory]::Exists($parent) -or (Test-Path -LiteralPath $root)) {
    throw 'Choose a fresh local installation directory under an existing trusted NTFS parent.'
}
$targetSid = Get-RdpSid $TargetUser
$callerSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$submitters = @($Submitter | ForEach-Object { Get-RdpSid $_ } | Sort-Object -Unique)
if (-not $submitters.Count) { throw 'Select at least one submitter.' }
$service = New-Object -ComObject Schedule.Service
$service.Connect()
$folder = $service.GetFolder('\')
if (@($folder.GetTasks(1) | Where-Object Name -eq $TaskName).Count) { throw "Task already exists: $TaskName" }

function New-RunnerDirectory([string]$Path, [string[]]$Writers, [string]$InboxOwner) {
    $acl = [Security.AccessControl.DirectorySecurity]::new()
    $acl.SetAccessRuleProtection($true,$false)
    $rights = @{}
    $readers = if ($InboxOwner) { @($targetSid,$InboxOwner) } else { @($targetSid) + $submitters }
    foreach ($sid in $readers) { $rights[$sid] = 'ReadAndExecute' }
    foreach ($sid in $Writers) { $rights[$sid] = 'Modify' }
    foreach ($sid in 'S-1-5-18','S-1-5-32-544',$callerSid) { $rights[$sid] = 'FullControl' }
    foreach ($sid in $rights.Keys) {
        $rule = [Security.AccessControl.FileSystemAccessRule]::new([Security.Principal.SecurityIdentifier]::new($sid),
            [Security.AccessControl.FileSystemRights]$rights[$sid], 'ContainerInherit,ObjectInherit','None','Allow')
        $acl.AddAccessRule($rule)
    }
    if ($InboxOwner) {
        # Permit atomic publication of files without granting ownership of the inbox directory.
        $ownerSid = [Security.Principal.SecurityIdentifier]::new($InboxOwner)
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($ownerSid, 'CreateFiles', 'None', 'None', 'Allow'))
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($ownerSid, 'Modify', 'ObjectInherit', 'InheritOnly', 'Allow'))
    }
    $null = [IO.Directory]::CreateDirectory($Path, $acl)
}

New-RunnerDirectory $root @()
foreach ($file in 'Common.ps1','Session.ps1','Worker.ps1','WorkerSupport.ps1','JobProcess.cs','rdp-test.ps1','Register-Project.ps1','Remove-RunnerTask.ps1') {
    [IO.File]::Copy((Join-Path $PSScriptRoot $file), (Join-Path $root $file))
}
$probe = Join-Path $root 'probe'
New-RunnerDirectory $probe @()
foreach ($file in Get-RdpSnapshotFiles (Join-Path $PSScriptRoot 'probe')) {
    $dest = Join-Path $probe $file
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
    [IO.File]::Copy((Join-Path (Join-Path $PSScriptRoot 'probe') $file), $dest)
}
$state = Join-Path $root 'state'
$registry = Join-Path $root 'registry'
$snapshots = Join-Path $root 'snapshots'
foreach ($dir in $state,$registry,$snapshots,(Join-Path $state 'inbox')) { New-RunnerDirectory $dir @() }
foreach ($dir in 'jobs','desktops') { New-RunnerDirectory (Join-Path $state $dir) @($targetSid) }
foreach ($sid in $submitters) { New-RunnerDirectory (Join-Path $state "inbox\$sid") @() $sid }
$config = [ordered]@{version=1; taskName=$TaskName; targetSid=$targetSid; submitterSids=$submitters
    registryRoot=$registry; snapshotRoot=$snapshots; stateRoot=$state}
Write-RdpJson (Join-Path $root 'runner.json') $config

$definition = $service.NewTask(0)
$definition.RegistrationInfo.Description = 'On-demand local RDP desktop tests'
$definition.Principal.UserId = $targetSid
$definition.Principal.LogonType = 3
$definition.Principal.RunLevel = 0
$definition.Settings.AllowDemandStart = $true
$definition.Settings.MultipleInstances = 0
$definition.Settings.ExecutionTimeLimit = 'PT0S'
$definition.Settings.DisallowStartIfOnBatteries = $false
$definition.Settings.StopIfGoingOnBatteries = $false
$action = $definition.Actions.Create(0)
$action.Path = Get-RdpPowerShell
$action.WorkingDirectory = $root
$action.Arguments = Get-RdpActionArguments $root
$rights = 'D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;' + $callerSid + ')'
foreach ($sid in @($targetSid) + $submitters | Sort-Object -Unique) { $rights += "(A;;GRGX;;;$sid)" }
# TASK_CREATE fails if another installer registered this name concurrently.
$null = $folder.RegisterTaskDefinition($TaskName,$definition,2,$targetSid,$null,3,$rights)
$config | ConvertTo-Json
