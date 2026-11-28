# Run from Windows PowerShell. Each invocation prints one JSON value on stdout.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Common.ps1"
. "$PSScriptRoot\Session.ps1"

function Get-RdpTask($Config) {
    $service = New-Object -ComObject Schedule.Service
    $service.Connect()
    $task = $service.GetFolder('\').GetTask($Config.taskName)
    $definition = $task.Definition
    $action = $definition.Actions.Item(1)
    # COM may expose a bare display name while XML retains the registered SID.
    $principalId = ([xml]$definition.XmlText).Task.Principals.Principal.UserId
    if (-not $task.Enabled -or -not $definition.Settings.AllowDemandStart -or
        $definition.Principal.RunLevel -ne 0 -or $definition.Principal.LogonType -ne 3 -or
        (Get-RdpSid $principalId) -ne $Config.targetSid -or
        $definition.Settings.MultipleInstances -ne 0 -or $definition.Triggers.Count -ne 0 -or $definition.Actions.Count -ne 1 -or
        $action.Type -ne 0 -or $action.Path -ne (Get-RdpPowerShell) -or $action.WorkingDirectory -ne $PSScriptRoot -or
        $action.Arguments -cne (Get-RdpActionArguments $PSScriptRoot)) {
        throw 'Registered task does not match the installed least-privilege worker.'
    }
    return $task
}

function Write-RdpReply($Value) { ConvertTo-Json -InputObject $Value -Depth 10 }

try {
    $command = $args[0]
    if ($command -notin 'sessions','probe','run','status','cancel') {
        throw 'Usage: rdp-test sessions | probe [--session N] | run --project NAME|MANIFEST --suite NAME [--session N] [--wait SECONDS] [--set NAME=VALUE] | status ID | cancel ID'
    }
    $identity = Get-RdpExecutionIdentity
    if ($command -eq 'sessions') {
        if ($args.Count -ne 1) { throw 'sessions takes no arguments.' }
        $console = Get-IsolatedConsoleSessionId
        $rows = @(foreach ($row in Get-IsolatedTestSessions) {
            $eligible = $row.Id -gt 0 -and $row.Id -ne $console -and $row.Id -ne $identity.Session -and $row.State -eq 0 -and
                $row.Protocol -eq 2 -and !$row.Error -and (Test-IsolatedSessionSid $row.UserSid)
            [pscustomobject]@{id=$row.Id;account=$row.Account;userSid=$row.UserSid;state=$row.State;protocol=$row.Protocol;eligible=$eligible;error=$row.Error}
        })
        Write-RdpReply $rows
        exit 0
    }

    $config = Get-RdpConfiguration
    if ($config.submitterSids -notcontains $identity.UserSid) { throw 'No registered inbox for this account.' }
    $inbox = Join-Path $config.stateRoot ('inbox\' + $identity.UserSid)
    if ($command -in 'status','cancel') {
        if ($args.Count -ne 2 -or $args[1] -cnotmatch '\A[0-9a-f]{32}\z') { throw "$command requires a canonical job ID." }
        $id = $args[1]
        $request = Read-RdpJson (Join-Path $inbox "$id.json")
        if ($request.id -cne $id) { throw 'Request identity mismatch.' }
        $status = Get-RdpStatus $config $request $inbox $identity.UserSid
        if ($command -eq 'cancel' -and $null -eq $status.exitCode) {
            $marker = [IO.File]::Open((Join-Path $inbox "$id.cancel"),'OpenOrCreate','Write','ReadWrite')
            $marker.Dispose()
            $status | Add-Member -Name cancellationRequested -Value $true -MemberType NoteProperty
        }
        Write-RdpReply $status
        exit ([int]$status.exitCode)
    }

    $options = @{}
    $overrides = @{}
    $allowed = @('--session','--wait')
    if ($command -eq 'run') { $allowed += @('--project','--suite','--set') }
    for ($i=1; $i -lt $args.Count; $i+=2) {
        $key = $args[$i]
        if ($key -cnotin $allowed -or $i+1 -ge $args.Count) { throw "Invalid or incomplete option: $key" }
        $value = [string]$args[$i+1]
        if ($key -eq '--set') {
            $parts = $value -split '=',2
            if ($parts.Count -ne 2 -or $overrides.ContainsKey($parts[0])) { throw 'Expected a unique --set NAME=VALUE.' }
            Assert-RdpName $parts[0]
            $overrides[$parts[0]] = $parts[1]
        } else {
            if ($options.ContainsKey($key)) { throw "Duplicate option: $key" }
            $options[$key] = $value
        }
    }
    $waitSeconds = 1800
    if ($options.ContainsKey('--wait') -and (-not [int]::TryParse($options['--wait'],[ref]$waitSeconds) -or $waitSeconds -lt 0)) { throw 'Invalid wait duration.' }
    $session = -1
    if ($options.ContainsKey('--session') -and (-not [int]::TryParse($options['--session'],[ref]$session) -or $session -le 0)) { throw 'Invalid explicit session ID.' }
    $project = $null
    $suite = $null
    $snapshot = $null
    $allowCurrent = $session -eq $identity.Session
    if ($command -eq 'run') {
        $project = $options['--project']
        $suite = $options['--suite']
        if (!$project -or !$suite) { throw 'run requires --project and --suite.' }
        if ($project -match '[\\/.]') {
            $manifest = (Get-Item -LiteralPath $project -ErrorAction Stop).FullName
            $project = (Read-RdpJson $manifest).project
            Assert-RdpName $project
            $entry = Read-RdpJson (Join-Path $config.registryRoot "$project.json")
            $registered = Join-Path $entry.snapshotRoot $entry.manifest
            if ((Get-FileHash -LiteralPath $manifest).Hash -ne (Get-FileHash -LiteralPath $registered).Hash) { throw 'Supplied manifest differs from the registered copy.' }
        }
        $bound = Resolve-RdpSuite $config $project $suite $identity.UserSid ([pscustomobject]$overrides)
        if ($allowCurrent -and !$bound.AllowCurrent) { throw 'This suite requires a separate RDP session.' }
        $snapshot = $bound.Snapshot
    }
    $select = @{OriginSessionId=$identity.Session;ConsoleSessionId=(Get-IsolatedConsoleSessionId);SessionId=$session;AllowCurrent=$allowCurrent}
    $target = Select-IsolatedTestSession -Sessions @(Get-IsolatedTestSessions) -User $config.targetSid @select
    if ($target.UserSid -ne $config.targetSid) { throw "Session $($target.Id) has no registered worker in this installation." }
    $task = Get-RdpTask $config
    $select.SessionId = $target.Id
    $select.ConsoleSessionId = Get-IsolatedConsoleSessionId
    $target = Select-IsolatedTestSession -Sessions @(Get-IsolatedTestSessions) -User $config.targetSid @select
    $id = [guid]::NewGuid().ToString('N')
    $request = [pscustomobject]@{version=1;id=$id;mode=$command;originSessionId=$identity.Session;targetSessionId=$target.Id
        targetUserSid=$target.UserSid;targetAccount=$target.Account;allowCurrent=$allowCurrent;project=$project;suite=$suite
        snapshot=$snapshot;overrides=[pscustomobject]$overrides;requestedAt=[DateTimeOffset]::UtcNow.ToString('o')}
    Write-RdpJson (Join-Path $inbox "$id.json") $request
    $receipt = @{time=[DateTimeOffset]::UtcNow.ToString('o');instance=$null;error=$null}
    try {
        $instance = $task.RunEx([string]$id,12,[int]$target.Id,[string]$target.UserSid)
        $receipt.instance = $instance.InstanceGuid
    } catch { $receipt.error = $_.Exception.Message }
    Write-RdpJson (Join-Path $inbox "$id.dispatch.json") $receipt
    [Console]::Error.WriteLine("Job $id -> session $($target.Id)")
    $timer = [Diagnostics.Stopwatch]::StartNew()
    do {
        $status = Get-RdpStatus $config $request $inbox $identity.UserSid
        if ($null -ne $status.exitCode) { Write-RdpReply $status; exit ([int]$status.exitCode) }
        if ($waitSeconds -eq 0) { Write-RdpReply $status; exit 0 }
        if ($timer.Elapsed.TotalSeconds -ge $waitSeconds) {
            $status | Add-Member -Name waitExpired -Value $true -MemberType NoteProperty
            Write-RdpReply $status
            exit 3
        }
        Start-Sleep -Milliseconds 250
    } while ($true)
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
