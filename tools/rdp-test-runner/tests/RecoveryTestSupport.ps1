# Shared by the installed-runner acceptance scripts. The caller supplies InstallRoot and SessionId.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$cli = (Get-Item -LiteralPath (Join-Path $InstallRoot 'rdp-test.ps1')).FullName
$config = [IO.File]::ReadAllText((Join-Path $InstallRoot 'runner.json')) | ConvertFrom-Json
$terminal = 'passed','testFailed','environmentFailed','timedOut','cancelled'
$owned = [Collections.Generic.HashSet[string]]::new()
$audit = [Collections.Generic.List[object]]::new()

function Require([bool] $Condition, [string] $ErrorText) {
    if (!$Condition) { throw $ErrorText }
}

function Require-RdpFields($Value, [string[]] $Names, [string] $Description) {
    Require ($null -ne $Value) "Missing $Description."
    $missing = @($Names | Where-Object { !$Value.PSObject.Properties[$_] })
    Require ($missing.Count -eq 0) "Incomplete $Description; missing $($missing -join ', '). Received: $($Value | ConvertTo-Json -Depth 4 -Compress)"
}

function Invoke-RecoveryCli([string[]] $Tokens) {
    # Reconnect as an ordinary new CLI process each time, including after wait timeout.
    $output = @(& (Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe') -NoProfile -NonInteractive -File $cli @Tokens)
    $code = $LASTEXITCODE
    $json = $output -join [Environment]::NewLine
    try { $value = $json | ConvertFrom-Json -ErrorAction Stop }
    catch { throw "Invalid CLI response (exit $code) for $($Tokens -join ' '): $json" }
    Require ($null -ne $value) "Empty CLI response (exit $code) for $($Tokens -join ' ')"
    [pscustomobject]@{Code=$code; Value=$value}
}

function Submit-Recovery([string] $Suite, [int] $WaitSeconds, [string[]] $Extra=@()) {
    $tokens = @('run','--project','recovery','--suite',$Suite,'--session',[string]$SessionId,'--wait',[string]$WaitSeconds)
    $reply = Invoke-RecoveryCli ($tokens + $Extra)
    Require-RdpFields $reply.Value @('id','state') 'submission reply'
    Require ($reply.Value.id -cmatch '\A[0-9a-f]{32}\z') "Run returned an invalid job ID: $($reply.Value | ConvertTo-Json -Compress)"
    [void]$owned.Add($reply.Value.id)
    $reply
}

function Get-JobDirectory([string] $Id) { Join-Path $config.stateRoot "jobs\$Id" }

function Wait-RecoveryTerminal([string] $Id) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        $status = Invoke-RecoveryCli @('status',$Id)
        Require-RdpFields $status.Value @('id','state') "status for $Id"
        Require ($status.Value.id -ceq $Id) 'Status returned a different job ID'
        if ($status.Value.state -in $terminal) {
            [void]$owned.Remove($Id)
            return $status.Value
        }
        Start-Sleep -Milliseconds 200
    } while ($clock.Elapsed.TotalSeconds -lt 50)
    throw "Timed out waiting for terminal status: $Id"
}

function Check-Result($Result, [string] $Suite, [string] $State, [int] $Code) {
    Require-RdpFields $Result @('id','suite','project','session','userSid','submitterSid','snapshot','state','exitCode','reason','error','processExitCode','artifacts') 'terminal result'
    $details = $Result | ConvertTo-Json -Depth 8 -Compress
    Require ($Result.suite -ceq $Suite -and $Result.project -ceq 'recovery' -and
        $Result.session -eq $SessionId -and $Result.userSid -eq $config.targetSid -and
        $Result.state -ceq $State -and $Result.exitCode -eq $Code) "Unexpected result: $details"
    $path = Join-Path (Get-JobDirectory $Result.id) 'result.json'
    if (![IO.File]::Exists($path) -and $Result.PSObject.Properties['recoverySource'] -and $Result.recoverySource -ceq 'scheduler-status') {
        $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
        Require ($Result.submitterSid -eq $sid) 'Observation receipt has the wrong submitter SID.'
        $path = Join-Path $config.stateRoot "inbox\$sid\$($Result.id).recovered.json"
    }
    Require ([IO.File]::Exists($path)) "No durable terminal receipt for $($Result.id) at $path."
    $published = [IO.File]::ReadAllText($path) | ConvertFrom-Json
    Require-RdpFields $published @('id','state','exitCode','session','userSid','snapshot') 'published receipt'
    Require ($published.id -ceq $Result.id -and $published.state -ceq $Result.state -and $published.exitCode -eq $Code) 'Published result differs from CLI status'
    Require ($published.snapshot -ceq $Result.snapshot -and $published.session -eq $SessionId -and $published.userSid -eq $config.targetSid) 'Published receipt lost its snapshot or target binding.'
    $audit.Add($published)
}

function Read-Record([string] $Id, [string] $Name) {
    $record = [IO.File]::ReadAllText((Join-Path (Get-JobDirectory $Id) "output\$Name")) | ConvertFrom-Json
    Require-RdpFields $record @('jobId','session','processId','processStartUtc','behavior') "fixture $Name"
    Require ($record.jobId -ceq $Id -and $record.session -eq $SessionId) "Unexpected fixture identity in $Name"
    $record
}

function Test-RecordedProcess($Record) {
    $process = Get-Process -Id $Record.processId -ErrorAction SilentlyContinue
    if (!$process) { return $false }
    try {
        # A recycled PID identifies a new process. Compare kernel creation times as well.
        return $process.StartTime.ToUniversalTime() -eq [DateTime]::Parse($Record.processStartUtc).ToUniversalTime()
    } catch {
        if (!(Get-Process -Id $Record.processId -ErrorAction SilentlyContinue)) { return $false }
        throw
    } finally { $process.Dispose() }
}

function Assert-Artifact($Result, [string] $Name) {
    $entries = @($Result.artifacts | Where-Object { $_.path -ceq $Name -and $_.present -and $_.bytes -gt 0 })
    Require ($entries.Count -eq 1) "Missing declared $Name for $($Result.id)"
}

function Wait-RecoveryOrphan([string] $Id) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $childRecord = $null
    do {
        $status = (Invoke-RecoveryCli @('status',$id)).Value
        Require ($status.state -notin $terminal) "Hold job ended early: $($status | ConvertTo-Json -Compress)"
        if ([IO.File]::Exists((Join-Path (Get-JobDirectory $id) 'output\child.json'))) {
            $childRecord = Read-Record $id 'child.json'
            $parentRecord = Read-Record $id 'parent.json'
            if (!(Test-RecordedProcess $parentRecord) -and (Test-RecordedProcess $childRecord)) { break }
        }
        Start-Sleep -Milliseconds 200
    } while ($clock.Elapsed.TotalSeconds -lt 40)
    Require ($null -ne $childRecord -and !(Test-RecordedProcess $parentRecord) -and
        (Test-RecordedProcess $childRecord) -and $status.state -ceq 'running') 'Expected an exited root with a live descendant and running status'
    return $childRecord
}
