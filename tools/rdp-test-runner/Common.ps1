# Shared by the installed dispatcher and worker. Windows PowerShell 5.1.
function Write-RdpJson {
    param([string]$Path, $Value, [switch]$Replace)
    $temp = Join-Path ([IO.Path]::GetDirectoryName($Path)) ([guid]::NewGuid().ToString('N') + '.tmp')
    try {
        [IO.File]::WriteAllText($temp, (ConvertTo-Json -InputObject $Value -Depth 12), [Text.UTF8Encoding]::new($false))
        if ($Replace) { [IO.File]::Replace($temp, $Path, [System.Management.Automation.Language.NullString]::Value) }
        else { [IO.File]::Move($temp, $Path) }
    } finally { if ([IO.File]::Exists($temp)) { [IO.File]::Delete($temp) } }
}

function Read-RdpJson([string]$Path) {
    [IO.File]::ReadAllText($Path, [Text.Encoding]::UTF8) | ConvertFrom-Json -ErrorAction Stop
}

function Get-RdpConfiguration {
    $config = Read-RdpJson (Join-Path $PSScriptRoot 'runner.json')
    if ($config.version -ne 1) { throw 'Unsupported installation format.' }
    $config
}

function Assert-RdpName([string]$Name) {
    if ($Name -cnotmatch '^[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}$' -or
        $Name -match '^(CON|AUX|PRN|NUL|COM[0-9]|LPT[0-9])$') { throw "Invalid project or suite name: '$Name'." }
}

function Assert-RdpRelativePath([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path)) { throw 'Empty snapshot or artifact path.' }
    foreach ($part in ($Path -split '[/\\]')) {
        if (-not $part -or $part.EndsWith('.') -or $part.EndsWith(' ') -or
            $part.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0 -or
            $part -match '^(CON|AUX|PRN|NUL|COM[0-9]|LPT[0-9])(\.|$)') {
            throw "Expected a plain relative path: '$Path'."
        }
    }
}

function Get-RdpSnapshotFiles([string]$Root, [switch]$IncludeDirectories) {
    $pending = [Collections.Generic.Stack[string]]::new()
    $pending.Push($Root)
    while ($pending.Count) {
        $dir = $pending.Pop()
        if ([IO.File]::GetAttributes($dir) -band [IO.FileAttributes]::ReparsePoint) { throw "Snapshot contains a link: $dir" }
        foreach ($path in [IO.Directory]::EnumerateFileSystemEntries($dir)) {
            $attrs = [IO.File]::GetAttributes($path)
            if ($attrs -band [IO.FileAttributes]::ReparsePoint) { throw "Snapshot contains a link: $path" }
            if ($attrs -band [IO.FileAttributes]::Directory) {
                $pending.Push($path)
                if ($IncludeDirectories) { $path.Substring($Root.Length + 1) + '\' }
            }
            else { $path.Substring($Root.Length + 1) }
        }
    }
}

function Get-RdpSnapshotId([string]$Root) {
    [string[]]$files = @(Get-RdpSnapshotFiles $Root -IncludeDirectories)
    [Array]::Sort($files, [StringComparer]::Ordinal)
    $index = [Text.StringBuilder]::new()
    foreach ($file in $files) {
        $hash = if ($file.EndsWith('\')) { 'directory' } else {
            (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Root $file) -ErrorAction Stop).Hash
        }
        $null = $index.Append($hash).Append(' ').Append($file).Append([char]10)
    }
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try { [BitConverter]::ToString($algorithm.ComputeHash([Text.Encoding]::UTF8.GetBytes($index.ToString()))).Replace('-','').ToLowerInvariant() }
    finally { $algorithm.Dispose() }
}

function ConvertTo-RdpSuite {
    param($Definition, [string]$Root, [string]$Snapshot, $Overrides)
    $fields = @('executable','arguments','workingDirectory','environment','timeoutSeconds','artifacts','desktopProbe','allowCurrent','argumentOverrides','fingerprints')
    foreach ($key in $Definition.PSObject.Properties.Name) {
        if ($key -notin $fields) { throw "Unknown suite field: $key" }
    }
    if ($Definition.executable -isnot [string]) { throw 'Expected executable.' }
    Assert-RdpRelativePath $Definition.executable
    $exe = Join-Path $Root $Definition.executable
    if (-not [IO.File]::Exists($exe) -or [IO.Path]::GetExtension($exe) -notin '.ps1','.exe') { throw "Expected an existing EXE or PowerShell script: $exe" }
    $cwd = $Root
    if ($Definition.workingDirectory -ne '.') {
        Assert-RdpRelativePath $Definition.workingDirectory
        $cwd = Join-Path $Root $Definition.workingDirectory
    }
    if (-not [IO.Directory]::Exists($cwd)) { throw "Missing working directory: $cwd" }
    if ($Definition.timeoutSeconds -isnot [int] -and $Definition.timeoutSeconds -isnot [long] -or
        $Definition.timeoutSeconds -lt 1 -or $Definition.timeoutSeconds -gt 86400) { throw 'timeoutSeconds must be an integer from 1 to 86400.' }
    foreach ($flag in 'desktopProbe','allowCurrent') {
        if ($Definition.PSObject.Properties[$flag] -and $Definition.$flag -isnot [bool]) { throw "Expected boolean: $flag" }
    }
    foreach ($field in 'arguments','artifacts','fingerprints') {
        if ($Definition.PSObject.Properties[$field] -and $Definition.$field -isnot [array]) { throw "Expected array: $field" }
        foreach ($item in $Definition.$field) {
            if ($item -isnot [string] -or $item.Contains([char]0)) { throw "Invalid string in $field." }
            if ($field -ne 'arguments') { Assert-RdpRelativePath $item }
            if ($field -eq 'fingerprints' -and -not [IO.File]::Exists((Join-Path $Root $item))) { throw "Missing fingerprinted file: $item" }
        }
    }
    $argv = [Collections.Generic.List[string]]::new()
    foreach ($arg in $Definition.arguments) { $argv.Add($arg) }
    foreach ($mapName in 'argumentOverrides','environment') {
        if ($Definition.PSObject.Properties[$mapName] -and $Definition.$mapName -isnot [pscustomobject]) { throw "Expected object: $mapName" }
    }
    $indices = @{}
    foreach ($rule in $Definition.argumentOverrides.PSObject.Properties) {
        Assert-RdpName $rule.Name
        $index = $rule.Value.index
        if (($index -isnot [int] -and $index -isnot [long]) -or $index -lt 0 -or $index -ge $argv.Count -or $indices.ContainsKey([int]$index)) { throw "Invalid override index: $($rule.Name)" }
        $indices[[int]$index] = $true
        if ($rule.Value.values -isnot [array] -or $rule.Value.values.Count -eq 0) { throw 'An argument override needs allowed values.' }
        foreach ($value in $rule.Value.values) {
            if ($value -isnot [string] -or $value.Contains([char]0)) { throw 'Expected literal argument values.' }
        }
    }
    if ($null -ne $Overrides -and $Overrides -isnot [pscustomobject]) { throw 'Expected overrides object.' }
    foreach ($option in $Overrides.PSObject.Properties) {
        $rule = $Definition.argumentOverrides.PSObject.Properties[$option.Name]
        if (-not $rule -or $option.Value -isnot [string] -or $rule.Value.values -cnotcontains $option.Value) { throw "Unregistered override or value: $($option.Name)" }
        $argv[[int]$rule.Value.index] = $option.Value
    }
    $environment = @{}
    foreach ($entry in $Definition.environment.PSObject.Properties) {
        if ($entry.Name -notmatch '^[a-zA-Z_][a-zA-Z_0-9]*$' -or $entry.Name -like 'RDP_TEST_*' -or
            $entry.Value -isnot [string] -or $entry.Value.Contains([char]0)) { throw "Invalid environment entry: $($entry.Name)" }
        $environment[$entry.Name] = $entry.Value.Replace('{snapshot}', $Root)
    }
    if ([IO.Path]::GetExtension($exe) -eq '.ps1') {
        $argv.InsertRange(0, [string[]]@('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$exe))
        $exe = Get-RdpPowerShell
    }
    [pscustomobject]@{Executable=$exe; Arguments=$argv.ToArray(); WorkingDirectory=$cwd; Environment=$environment
        TimeoutSeconds=[int]$Definition.timeoutSeconds; Artifacts=[string[]]$Definition.artifacts
        Snapshot=$Snapshot; AllowCurrent=[bool]$Definition.allowCurrent; DesktopProbe=[bool]$Definition.desktopProbe}
}

function Resolve-RdpSuite {
    param($Config, [string]$Project, [string]$Suite, [string]$SubmitterSid, $Overrides)
    Assert-RdpName $Project
    Assert-RdpName $Suite
    $record = Read-RdpJson (Join-Path $Config.registryRoot "$Project.json")
    if ($record.project -cne $Project -or $record.submitterSids -notcontains $SubmitterSid) { throw "Project '$Project' is not registered for this submitter." }
    $root = $record.snapshotRoot
    $snapshot = Get-RdpSnapshotId $root
    if ($snapshot -cne $record.snapshot) { throw "Registered snapshot changed on disk: $Project" }
    $manifest = Read-RdpJson (Join-Path $root $record.manifest)
    $entry = $manifest.suites.PSObject.Properties[$Suite]
    if ($manifest.version -ne 1 -or $manifest.project -cne $Project -or -not $entry -or $entry.Name -cne $Suite) { throw "Unknown project version or suite: $Project/$Suite" }
    ConvertTo-RdpSuite -Definition $entry.Value -Root $root -Snapshot $snapshot -Overrides $Overrides
}

function Get-RdpSid([string]$User) {
    if ($User -like 'S-1-*') { return [Security.Principal.SecurityIdentifier]::new($User).Value }
    ([Security.Principal.NTAccount]::new($User)).Translate([Security.Principal.SecurityIdentifier]).Value
}

function Get-RdpPowerShell { Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe' }

function Get-RdpActionArguments([string]$InstallRoot) {
    '-NoProfile -WindowStyle Hidden -NonInteractive -ExecutionPolicy Bypass -File "' + (Join-Path $InstallRoot 'Worker.ps1') + '" -JobId "$(Arg0)"'
}

function Get-RdpJobArtifacts {
    param([string]$Output, [string[]]$Names)
    if ([IO.File]::GetAttributes($Output) -band [IO.FileAttributes]::ReparsePoint) { throw 'Artifact output directory is a reparse point.' }
    foreach ($name in $Names) {
        Assert-RdpRelativePath $name
        $path = $Output
        foreach ($segment in ($name -split '[/\\]')) {
            $path = Join-Path $path $segment
            if (![IO.Directory]::Exists($path) -and ![IO.File]::Exists($path)) { break }
            if ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint) {
                throw "Artifact path contains a reparse point: $name"
            }
        }
        $filePath = Join-Path $Output $name
        $file = [IO.FileInfo]::new($filePath)
        [pscustomobject]@{path=$name; present=$file.Exists; bytes=if ($file.Exists) {$file.Length} else {$null}}
    }
}

function Assert-RdpRecordBinding($Record, $Request, [string]$SubmitterSid) {
    if ($Request.id -cnotmatch '\A[0-9a-f]{32}\z' -or $Record.id -cne $Request.id -or
        !(Test-IsolatedInteger $Record.session) -or $Record.session -ne $Request.targetSessionId -or
        $Record.userSid -ne $Request.targetUserSid -or $Record.account -ne $Request.targetAccount -or
        $Record.submitterSid -ne $SubmitterSid -or $Record.mode -cne $Request.mode -or
        $Record.originSessionId -ne $Request.originSessionId -or $Record.project -cne $Request.project -or
        $Record.suite -cne $Request.suite -or $Record.snapshot -cne $Request.snapshot) {
        throw "Result binding mismatch for $($Request.id)."
    }
}

function Test-RdpInstanceRunning($Config, [guid]$Instance) {
    $task = Get-RdpTask $Config
    foreach ($running in $task.GetInstances(0)) {
        if ([guid]$running.InstanceGuid -eq $Instance) { return $true }
    }
    return $false
}

function Test-RdpClaimReleased([string]$JobDirectory) {
    # The new worker holds this handle through result publication. Legacy jobs left the
    # claimed marker closed; their exact RunEx instance is checked by the dispatcher.
    try {
        $marker = [IO.File]::Open((Join-Path $JobDirectory 'claimed'),'Open','Read','Read')
        $marker.Dispose()
        return $true
    } catch [IO.IOException] {
        if (($_.Exception.HResult -band 65535) -in @(32,33)) { return $false }
        throw
    }
}

function New-RdpObservedFailure($Started, [string]$JobDirectory, [string]$Source, [string]$Instance) {
    $rows = @(Get-IsolatedTestSessions | Where-Object Id -eq $Started.session)
    $reason = 'workerStopped'
    if (!$rows.Count) { $reason = 'removed' }
    elseif ($rows.Count -eq 1 -and $rows[0].UserSid -and $rows[0].UserSid -ne $Started.userSid) { $reason = 'removed' }
    elseif ($rows.Count -eq 1 -and $rows[0].State -eq 4) { $reason = 'disconnected' }
    $record = [ordered]@{}
    foreach ($field in $Started.PSObject.Properties) { $record[$field.Name] = $field.Value }
    $record.Remove('declaredArtifacts')
    $record.state = 'environmentFailed'
    $record.exitCode = 1
    $record.reason = $reason
    $record.error = "The worker stopped before reporting completion. Target session $($Started.session) observed as '$reason'."
    $record.recoverySource = $Source
    $record.dispatchInstance = $Instance
    $record.finishTimeSource = 'observation'
    $record.finished = [DateTime]::UtcNow.ToString('o')
    $record.observedWtsState = if ($rows.Count -eq 1) { $rows[0].State } else { $null }
    $record.processExitCode = $null
    $record.probeExitCode = $null
    $record.artifacts = @()
    $record.logs = @()
    $output = Join-Path $JobDirectory 'output'
    try {
        $record.logs = @(Get-RdpJobArtifacts $JobDirectory @('stdout.txt','stderr.txt'))
        if ([IO.Directory]::Exists($output)) {
            $names = if ($Started.PSObject.Properties['declaredArtifacts']) { $Started.declaredArtifacts }
                     else { Get-RdpSnapshotFiles $output }
            $record.artifacts = @(Get-RdpJobArtifacts $output @($names | Where-Object { $_ }))
        }
    } catch { $record.artifactError = $_.Exception.Message }
    return [pscustomobject]$record
}

function Publish-RdpObservation([string]$Path, $Value) {
    try { Write-RdpJson -Path $Path -Value $Value }
    catch [IO.IOException] {
        if (![IO.File]::Exists($Path)) { throw }
        # Another observer or the worker published first. The caller validates the winner.
    }
    return Read-RdpJson $Path
}

function Get-RdpTerminalStatus($Result, $Request, [string]$SubmitterSid, [string]$Dir) {
    Assert-RdpRecordBinding $Result $Request $SubmitterSid
    if ($Result.state -cnotin 'passed','testFailed','environmentFailed','timedOut','cancelled' -or
        !(Test-IsolatedInteger $Result.exitCode) -or ($Result.state -ceq 'passed') -ne ($Result.exitCode -eq 0)) {
        throw "Result binding mismatch for $($Request.id); invalid terminal state/exit code."
    }
    $Result | Add-Member -Force -Name jobDirectory -Value $Dir -MemberType NoteProperty
    return $Result
}

function Get-RdpStatus($Config, $Request, [string]$Inbox, [string]$SubmitterSid) {
    if ($Request.id -cnotmatch '\A[0-9a-f]{32}\z' -or $Request.targetUserSid -ne $Config.targetSid) { throw 'Invalid job binding.' }
    $dir = Join-Path $Config.stateRoot ('jobs\' + $Request.id)
    $resultPath = Join-Path $dir 'result.json'
    if ([IO.File]::Exists($resultPath)) {
        return Get-RdpTerminalStatus (Read-RdpJson $resultPath) $Request $SubmitterSid $dir
    }
    $startPath = Join-Path $dir 'started.json'
    $started = $null
    $status = [ordered]@{id=$Request.id;state='queued';exitCode=$null;jobDirectory=$dir}
    if ([IO.File]::Exists($startPath)) {
        $started = Read-RdpJson $startPath
        Assert-RdpRecordBinding $started $Request $SubmitterSid
        if ($started.state -cne 'running' -or $null -ne $started.exitCode) { throw 'Invalid worker start record.' }
        $status.state = 'running'
    }
    $receipt = Join-Path $Inbox ($Request.id + '.dispatch.json')
    if (![IO.File]::Exists($receipt)) { return [pscustomobject]$status }
    $dispatch = Read-RdpJson $receipt
    if ($dispatch.error) {
        if ($started) { throw 'Dispatch failure conflicts with the worker start record.' }
        $status.state = 'environmentFailed'; $status.exitCode = 1; $status.error = $dispatch.error
        return [pscustomobject]$status
    }
    if (!$started -and ([DateTimeOffset]::UtcNow - [DateTimeOffset]::Parse($dispatch.time)).TotalSeconds -lt 15) {
        return [pscustomobject]$status
    }
    $instance = [guid]$dispatch.instance
    if ($instance -eq [guid]::Empty) { throw 'Missing RunEx instance GUID.' }
    if (Test-RdpInstanceRunning $Config $instance) { return [pscustomobject]$status }
    if ([IO.File]::Exists($resultPath)) { return Get-RdpTerminalStatus (Read-RdpJson $resultPath) $Request $SubmitterSid $dir }
    if (!$started) {
        if ([IO.File]::Exists($startPath)) { return Get-RdpStatus $Config $Request $Inbox $SubmitterSid }
        $status.state = 'environmentFailed'; $status.exitCode = 1
        $status.error = 'The scheduled instance ended before publishing its execution identity.'
        return [pscustomobject]$status
    }
    if (!(Test-RdpClaimReleased $dir)) { return [pscustomobject]$status }
    if (!$started.PSObject.Properties['declaredArtifacts']) {
        # Older workers closed the claim marker immediately after creation. Check their
        # desktop lock as well before trusting a missing RunEx instance from an old receipt.
        $legacyLock = Join-Path $Config.stateRoot "desktops\$($started.session).lock"
        if ([IO.File]::Exists($legacyLock)) {
            try {
                $handle = [IO.File]::Open($legacyLock,'Open','Read','ReadWrite')
                $handle.Dispose()
            } catch [IO.IOException] {
                if (($_.Exception.HResult -band 65535) -in @(32,33)) { return [pscustomobject]$status }
                throw
            }
        }
    }

    $inboxPath = Join-Path $Inbox ($Request.id + '.recovered.json')
    $record = $null
    if (![IO.File]::Exists($inboxPath)) {
        $record = New-RdpObservedFailure $started $dir 'scheduler-status' $instance.ToString('D')
        if ($SubmitterSid -eq $Config.targetSid) {
            try { $record = Publish-RdpObservation $resultPath $record }
            catch [UnauthorizedAccessException] { $record = Publish-RdpObservation $inboxPath $record }
        } else { $record = Publish-RdpObservation $inboxPath $record }
    }
    # A protected worker result always wins, including publication concurrent with this poll.
    if ([IO.File]::Exists($resultPath)) { return Get-RdpTerminalStatus (Read-RdpJson $resultPath) $Request $SubmitterSid $dir }
    $record = Read-RdpJson $inboxPath
    Assert-RdpRecordBinding $record $Request $SubmitterSid
    if ($record.state -cne 'environmentFailed' -or $record.exitCode -ne 1 -or $null -ne $record.processExitCode -or
        $record.recoverySource -cne 'scheduler-status' -or $record.finishTimeSource -cne 'observation' -or
        $record.reason -cnotin 'disconnected','removed','workerStopped' -or $record.started -ne $started.started -or
        [guid]$record.dispatchInstance -ne $instance) { throw 'Invalid submitter recovery receipt.' }
    return Get-RdpTerminalStatus $record $Request $SubmitterSid $dir
}
