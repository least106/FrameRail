# Static Task Scheduler action. The only invocation argument is the job nonce.
param([string]$JobId)
$ErrorActionPreference = 'Stop'
if ($args.Count -ne 0 -or $JobId -cnotmatch '\A[0-9a-f]{32}\z' -or $JobId -eq [guid]::Empty.ToString('N')) {
    [Console]::Error.WriteLine('The task action requires exactly one canonical job ID.')
    exit 1
}
. "$PSScriptRoot\Common.ps1"
. "$PSScriptRoot\Session.ps1"
. "$PSScriptRoot\WorkerSupport.ps1"
try {
    $config = Get-RdpConfiguration
    exit (Invoke-RdpWorker -Config $config -JobId $JobId)
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
