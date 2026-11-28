$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Common.ps1"
$config = Get-RdpConfiguration
$service = New-Object -ComObject Schedule.Service
$service.Connect()
$folder = $service.GetFolder('\')
$task = $folder.GetTask($config.taskName)
$action = $task.Definition.Actions.Item(1)
$principalId = ([xml]$task.Definition.XmlText).Task.Principals.Principal.UserId
if ((Get-RdpSid $principalId) -ne $config.targetSid -or $task.Definition.Principal.LogonType -ne 3 -or
    $task.Definition.Principal.RunLevel -ne 0 -or $task.Definition.Triggers.Count -ne 0 -or
    $task.Definition.Actions.Count -ne 1 -or $action.Type -ne 0 -or $action.Path -ne (Get-RdpPowerShell) -or
    $action.Arguments -cne (Get-RdpActionArguments $PSScriptRoot) -or $action.WorkingDirectory -ne $PSScriptRoot -or
    $task.GetInstances(0).Count -or $task.State -in 2,4) { throw 'Task action changed or an instance is still active.' }
$folder.DeleteTask($config.taskName,0)
Write-Output "Removed task $($config.taskName). Installation and job evidence: $PSScriptRoot"
