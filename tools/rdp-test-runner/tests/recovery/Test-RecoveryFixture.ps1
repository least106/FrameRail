# Silent integration fixture. Every file belongs to one runner job.
param([Parameter(Mandatory,Position=0)][ValidateSet('hang','finish','fail','child-hang','child-finish')][string]$Behavior)
$ErrorActionPreference = 'Stop'
$self = [Diagnostics.Process]::GetCurrentProcess()
if ($env:RDP_TEST_JOB_ID -cnotmatch '\A[0-9a-f]{32}\z' -or !$env:RDP_TEST_OUTPUT -or
    [string]$self.SessionId -ne $env:RDP_TEST_SESSION_ID) { throw 'Missing runner job binding.' }

function Write-FixtureRecord([string] $Name) {
    $record = [ordered]@{jobId=$env:RDP_TEST_JOB_ID; session=$self.SessionId; processId=$PID
        processStartUtc=$self.StartTime.ToUniversalTime().ToString('o'); behavior=$Behavior}
    $file = Join-Path $env:RDP_TEST_OUTPUT $Name
    [IO.File]::WriteAllText("$file.tmp", ($record | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
    [IO.File]::Move("$file.tmp", $file)
}

if ($Behavior -eq 'fail') {
    Write-FixtureRecord 'failure.json'
    [Console]::WriteLine("out $env:RDP_TEST_JOB_ID")
    [Console]::Error.WriteLine("err $env:RDP_TEST_JOB_ID")
    exit 23
}
if ($Behavior -in 'child-hang','child-finish') {
    Write-FixtureRecord 'child.json'
    if ($Behavior -eq 'child-hang') { Start-Sleep -Seconds 630; exit 99 }
    exit 0
}

Write-FixtureRecord 'parent.json'
# The script path comes from the registered snapshot; Behavior is an enumerated value.
$start = [Diagnostics.ProcessStartInfo]::new()
$start.FileName = Join-Path $PSHOME 'powershell.exe'
$start.Arguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + $PSCommandPath + '" child-' + $Behavior
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$child = [Diagnostics.Process]::Start($start)
$child.Dispose()
exit 0
