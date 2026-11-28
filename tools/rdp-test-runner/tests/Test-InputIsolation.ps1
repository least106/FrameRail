#requires -Version 5.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$InstallRoot,
      [Parameter(Mandatory)][ValidateRange(1,2147483647)][int]$SessionId,
      [Parameter(Mandatory)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
$origin = [Diagnostics.Process]::GetCurrentProcess().SessionId
if ($origin -eq 0 -or $origin -eq $SessionId) { throw 'Source and target must be separate interactive sessions.' }
$cli = (Get-Item -LiteralPath (Join-Path $InstallRoot 'rdp-test.ps1')).FullName
$config = Get-Content -LiteralPath (Join-Path $InstallRoot 'runner.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$shell = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'
$id = [guid]::NewGuid().ToString('N')
$directory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath((Join-Path $OutputDirectory "input-isolation-$id"))
$null = New-Item -ItemType Directory -Path $directory
$summary = [ordered]@{ id=$id; directory=$directory; originSessionId=$origin; targetSessionId=$SessionId
    started=[DateTime]::UtcNow.ToString('o'); finished=$null; observed=$null; jobs=@(); verified=$false; error=$null }
function Invoke-CheckedCli([string]$Name, [string[]]$Arguments) {
    $err = Join-Path $directory "$Name.stderr.txt"
    # Preserve native stderr (including the submitted job ID). Windows PowerShell
    # wraps redirected native stderr in ErrorRecords even for exit code zero.
    $saved = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        $stdout = & $shell -NoProfile -File $cli @Arguments 2> $err
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $saved }
    $json = $stdout -join [Environment]::NewLine
    $json | Set-Content -LiteralPath (Join-Path $directory "$Name.json") -Encoding UTF8
    if ($code -ne 0) { throw "CLI returned $code during $Name. See $directory and the submitted job ID." }
    return ($json | ConvertFrom-Json)
}
$observer = $null
try {
    $sessions = Invoke-CheckedCli 'sessions' @('sessions')
    $target = @($sessions | Where-Object { $_.id -eq $SessionId -and $_.eligible -and $_.state -eq 0 -and
        $_.protocol -eq 2 -and $_.userSid -eq $config.targetSid -and !$_.error })
    if ($target.Count -ne 1) { throw 'Specified target is not a separate active RDP desktop for the registered worker.' }
    $summary.targetSid = $target[0].userSid
    $measure = Join-Path $PSScriptRoot 'Measure-SourceDesktop.ps1'
    $ready = Join-Path $directory 'observer.ready'
    $observer = Start-Job -ScriptBlock {
        param($script, $signal)
        $ErrorActionPreference = 'Stop'
        & $script -Seconds 40 -ReadyFile $signal
    } -ArgumentList $measure,$ready
    $startup = [Diagnostics.Stopwatch]::StartNew()
    while (-not [IO.File]::Exists($ready)) {
        if ($observer.State -in 'Failed','Completed','Stopped') {
            Receive-Job -Job $observer -ErrorAction Stop | Out-Null
            throw 'Source desktop sampler exited before its first observation.'
        }
        if ($startup.Elapsed.TotalSeconds -gt 10) { throw 'Source desktop sampler could not start.' }
        Start-Sleep -Milliseconds 100
    }
    $active = [Diagnostics.Stopwatch]::StartNew()
    $projects = @('desktop-sample','framerai')
    $index = 0
    while ($active.Elapsed.TotalSeconds -lt 28) {
        $project = $projects[$index % 2]
        $index++
        $label = '{0:d2}-{1}' -f $index,$project
        $result = Invoke-CheckedCli $label @('run','--project',$project,'--suite','smoke','--session',"$SessionId",'--wait','135')
        $summary.jobs += $result
        if ($result.originSessionId -ne $origin -or $result.session -ne $SessionId -or $result.userSid -ne $target[0].userSid -or
            $result.protocol -ne 2 -or $result.project -cne $project -or $result.state -ne 'passed') {
            throw "Job binding or suite result differs from the submitted case: $($result.id)"
        }
        & (Join-Path $PSScriptRoot 'Confirm-DesktopResult.ps1') -JobDirectory $result.jobDirectory |
            Set-Content -LiteralPath (Join-Path $directory "$label.verified.json") -Encoding UTF8
    }
    if ($index -lt 2) { throw 'The measured interval did not include both projects.' }
} catch {
    $summary.error = $_.Exception.Message
} finally {
    if ($null -ne $observer) {
        try {
            if (-not (Wait-Job -Job $observer -Timeout 50)) { throw 'Source desktop sampler did not finish.' }
            $raw = (Receive-Job -Job $observer -ErrorAction Stop) -join [Environment]::NewLine
            $raw | Set-Content -LiteralPath (Join-Path $directory 'source-observation.json') -Encoding UTF8
            $summary.observed = $raw | ConvertFrom-Json
            $observation = $summary.observed
            if ($observation.originSessionId -ne $origin -or $observation.samples -lt 1 -or
                $observation.foregroundInOtherSession -ne 0 -or $observation.foregroundUnavailable -ne 0) {
                throw 'Source foreground observations were unavailable or in a different session.'
            }
            foreach ($result in $summary.jobs) {
                if ([DateTimeOffset]::Parse($result.started) -lt [DateTimeOffset]::Parse($observation.started) -or
                    [DateTimeOffset]::Parse($result.finished) -gt [DateTimeOffset]::Parse($observation.finished)) {
                    throw "Source sampling did not cover all of job $($result.id)."
                }
            }
        } catch {
            $summary.error = (@($summary.error,$_.Exception.Message) | Where-Object { $_ }) -join ' / '
        } finally {
            if ($observer.State -notin 'Completed','Failed','Stopped') { Stop-Job -Job $observer }
            Remove-Job -Job $observer
        }
    }
    $summary.finished = [DateTime]::UtcNow.ToString('o')
    # Input timestamp changes also include mouse activity. Whether typing was
    # interrupted is determined from the operator's own observation.
    $summary.verified = !$summary.error
    $summary | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $directory 'summary.json') -Encoding UTF8
}
Write-Output $directory
if ($summary.error) { throw $summary.error }
