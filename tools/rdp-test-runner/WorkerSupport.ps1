# Called by Worker.ps1 after loading the installed configuration.
function Find-RdpSubmission {
    param($Config, [string]$JobId)
    if ($JobId -cnotmatch '\A[0-9a-f]{32}\z' -or $JobId -eq [guid]::Empty.ToString('N')) {
        throw 'Expected a non-empty job nonce in canonical form.'
    }
    $matchesFound = @(foreach ($sid in $Config.submitterSids) {
        if (!(Test-IsolatedSessionSid $sid)) { throw 'Invalid submitter SID in the installation.' }
        $directory = Join-Path $Config.stateRoot "inbox\$sid"
        $path = Join-Path $directory "$JobId.json"
        if ([IO.File]::Exists($path)) {
            foreach ($item in @($directory, $path)) {
                if ([IO.File]::GetAttributes($item) -band [IO.FileAttributes]::ReparsePoint) {
                    throw 'Submission inboxes and requests must be ordinary local paths.'
                }
            }
            [pscustomobject]@{Sid=$sid; Path=$path; Cancel=(Join-Path $directory "$JobId.cancel")}
        }
    })
    if ($matchesFound.Count -ne 1) { throw "Expected one registered submission for $JobId, found $($matchesFound.Count)." }
    return $matchesFound[0]
}

function Read-RdpSubmission {
    param([string]$Path)
    $stream = [IO.File]::Open($Path, 'Open', 'Read', 'Read')
    try {
        if ($stream.Length -gt 1048576) { throw 'Job request exceeds 1 MiB.' }
        $reader = [IO.StreamReader]::new($stream, [Text.UTF8Encoding]::new($false,$true), $true)
        try { return ($reader.ReadToEnd() | ConvertFrom-Json -ErrorAction Stop) }
        catch { throw 'Request body must be a valid UTF-8 JSON object.' }
        finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
}

function Enter-RdpDesktop {
    param([string]$StateRoot, [int]$SessionId)
    # Keep this file across jobs. Removing it after close can race with the next opener.
    $path = Join-Path $StateRoot "desktops\$SessionId.lock"
    try { return [IO.File]::Open($path, 'OpenOrCreate', 'ReadWrite', 'None') }
    catch [IO.IOException] {
        if (($_.Exception.HResult -band 65535) -in @(32,33)) { return $null }
        throw
    }
}

function ConvertTo-RdpTime($Value) {
    if ($Value -is [DateTimeOffset]) { return $Value }
    if ($Value -is [DateTime]) { return [DateTimeOffset]$Value }
    $time = [DateTimeOffset]::MinValue
    if ($Value -isnot [string] -or ![DateTimeOffset]::TryParseExact($Value, 'o',
        [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::None, [ref]$time)) {
        throw 'Expected a round-trip timestamp in the job record.'
    }
    return $time
}

function Get-RdpDesktopOccupant($Lock) {
    if ($Lock.Length -ne 32) { return }
    $bytes = [byte[]]::new(32)
    $Lock.Position = 0
    if ($Lock.Read($bytes,0,32) -ne 32) { return }
    $previous = [Text.Encoding]::ASCII.GetString($bytes)
    if ($previous -cmatch '\A[0-9a-f]{32}\z') { return $previous }
}

function Test-RdpDesktopOverlap($Lock, $Config, $Identity, [DateTimeOffset]$RequestedAt) {
    $previous = Get-RdpDesktopOccupant $Lock
    if (!$previous) { return $false }
    $dir = Join-Path $Config.stateRoot "jobs\$previous"
    $path = Join-Path $dir 'result.json'
    $startPath = Join-Path $dir 'started.json'
    if (![IO.File]::Exists($path) -and [IO.File]::Exists($startPath)) {
        # Holding the desktop lock proves that the previous owner has released it.
        # Rebuild from the protected start, never from a submitter's recovered receipt.
        try {
            $started = Read-RdpJson $startPath
            $submission = Find-RdpSubmission $Config $previous
            $request = Read-RdpSubmission $submission.Path
            Assert-RdpBinding $request $previous $Identity $submission.Sid
            Assert-RdpRecordBinding $started $request $submission.Sid
            if ($started.state -cne 'running' -or $null -ne $started.exitCode) { throw 'Invalid start record.' }
            if (Test-RdpClaimReleased $dir) {
                $observed = New-RdpObservedFailure $started $dir 'worker-lock' $null
                $null = Publish-RdpObservation $path $observed
            }
        } catch {
            Write-Warning "Could not reconcile previous job $previous on this idle desktop: $($_.Exception.Message)"
        }
    }
    if (![IO.File]::Exists($path)) { return $false }
    $result = Read-RdpJson $path
    if ($result.id -cne $previous -or $result.session -ne $Identity.Session) { throw 'Previous desktop receipt has a different identity.' }
    if ($result.finishTimeSource -ceq 'observation') { return $false }
    $finished = ConvertTo-RdpTime $result.finished
    $started = ConvertTo-RdpTime $result.started
    # A wall clock adjustment must not reserve a presently idle desktop into the future.
    return ($started -le $finished -and $finished -le [DateTimeOffset]::UtcNow -and $RequestedAt -lt $finished)
}

function Set-RdpDesktopOccupant($Lock, [string]$JobId) {
    $bytes = [Text.Encoding]::ASCII.GetBytes($JobId)
    $Lock.SetLength(0)
    $Lock.Position = 0
    $Lock.Write($bytes,0,$bytes.Length)
    $Lock.Flush($true)
}

function Assert-RdpRunReady {
    param($Context)
    if ([IO.File]::Exists($Context.Cancel)) {
        $Context.Result.state = 'cancelled'
        $Context.Result.exitCode = 125
        throw 'Cancellation requested.'
    }
    if ($Context.Clock.Elapsed.TotalSeconds -ge $Context.Seconds) {
        $Context.Result.state = 'timedOut'
        $Context.Result.exitCode = 124
        throw "Job exceeded its $($Context.Seconds) second runtime limit."
    }
    return Assert-RdpLiveDesktop $Context.Request $Context.JobId $Context.Identity $Context.SubmitterSid
}

function Invoke-RdpJobProcess {
    param($Context, [string]$Program, [string[]]$Arguments, [string]$WorkingDirectory,
        [hashtable]$Environment, [string]$Output, [string]$LogDirectory, [string]$ExitCodeField)
    $childEnvironment = $Environment.Clone()
    foreach ($key in $Environment.Keys) {
        $childEnvironment[$key] = $Environment[$key].Replace('{output}', $Output)
    }
    $childEnvironment['RDP_TEST_OUTPUT'] = $Output
    $childEnvironment['RDP_TEST_JOB_ID'] = $Context.JobId
    $childEnvironment['RDP_TEST_SESSION_ID'] = [string]$Context.Identity.Session
    [string[]]$childArguments = @(foreach ($argument in $Arguments) { $argument.Replace('{output}', $Output) })
    if (!('RdpTest.JobProcess' -as [type])) { Add-Type -Path "$PSScriptRoot\JobProcess.cs" -ErrorAction Stop }
    $null = Assert-RdpRunReady $Context
    $process = [RdpTest.JobProcess]::Start($Program, $childArguments, $WorkingDirectory, $childEnvironment,
        (Join-Path $LogDirectory 'stdout.txt'), (Join-Path $LogDirectory 'stderr.txt'))
    try {
        # Calling the getter as a method preserves native failures in Windows PowerShell 5.1.
        while ($process.get_ActiveProcesses() -gt 0) {
            $null = Assert-RdpRunReady $Context
            $remaining = ($Context.Seconds * 1000) - $Context.Clock.ElapsedMilliseconds
            Start-Sleep -Milliseconds ([Math]::Max(1L, [Math]::Min(150L, $remaining)))
        }
    } finally {
        try {
            if ($process.get_ActiveProcesses() -gt 0) { $process.TerminateAndWait([uint32]$Context.Result.exitCode) }
            $Context.Result[$ExitCodeField] = $process.get_ExitCode()
        } finally { $process.Dispose() }
    }
}

function Resolve-RdpBoundSuite {
    param($Context, $Config)
    $request = $Context.Request
    $suite = Resolve-RdpSuite -Config $Config -Project $request.project -Suite $request.suite -SubmitterSid $Context.SubmitterSid -Overrides $request.overrides
    if ($suite.Snapshot -cne $request.snapshot) { throw 'The installed snapshot differs from the submitted snapshot. Submit a new job.' }
    if ($request.allowCurrent -and !$suite.AllowCurrent) { throw 'The registered project requires a separate dispatching session.' }
    return $suite
}

function Invoke-RdpWorker {
    param($Config, [string]$JobId)
    $submission = Find-RdpSubmission $Config $JobId
    $identity = Get-RdpExecutionIdentity
    if ($identity.Elevated -or $identity.UserSid -ne $Config.targetSid) {
        throw 'The scheduled task must run as the configured limited test account.'
    }
    $jobDirectory = Join-Path $Config.stateRoot "jobs\$JobId"
    [void][IO.Directory]::CreateDirectory($jobDirectory)
    # Only the successful claimer may publish a final result, even on validation failure.
    $claim = [IO.File]::Open((Join-Path $jobDirectory 'claimed'), 'CreateNew', 'Write', 'None')
    $result = [ordered]@{
        id=$JobId; state='environmentFailed'; exitCode=1; reason=$null; error=$null
        session=$identity.Session; userSid=$identity.UserSid; account=$identity.Account; submitterSid=$submission.Sid
        project=$null; suite=$null; snapshot=$null; mode=$null; originSessionId=$null
        requestedAt=$null; started=[DateTime]::UtcNow.ToString('o'); finished=$null; inputDesktop=$null; protocol=$null; station=$null
        processExitCode=$null; probeExitCode=$null; artifacts=@()
    }
    $desktopLock = $null
    $suite = $null
    $output = Join-Path $jobDirectory 'output'
    try {
        $request = Read-RdpSubmission $submission.Path
        Assert-RdpBinding $request $JobId $identity $submission.Sid
        foreach ($field in @('mode','originSessionId','project','suite','snapshot')) { $result[$field] = $request.$field }
        $requestedAt = ConvertTo-RdpTime $request.requestedAt
        $result.requestedAt = $requestedAt.ToString('o')
        $desktopLock = Enter-RdpDesktop $Config.stateRoot $identity.Session
        if ($null -eq $desktopLock -or (Test-RdpDesktopOverlap $desktopLock $Config $identity $requestedAt)) {
            $result.reason = 'busy'
            throw "Desktop $($identity.Session) was occupied during this submission."
        }
        Set-RdpDesktopOccupant $desktopLock $JobId
        $context = [pscustomobject]@{Request=$request; JobId=$JobId; Identity=$identity; SubmitterSid=$submission.Sid
            Cancel=$submission.Cancel; Clock=[Diagnostics.Stopwatch]::StartNew(); Seconds=60; Result=$result}
        $live = Assert-RdpRunReady $context
        $result.inputDesktop = 'Default'
        $result.protocol = $live.Protocol
        $result.station = $live.StationName
        if ($request.mode -eq 'run') {
            $suite = Resolve-RdpBoundSuite $context $Config
            $context.Seconds = $suite.TimeoutSeconds
            $context.Clock.Restart()
        }
        [void][IO.Directory]::CreateDirectory($output)
        $started = [ordered]@{}
        foreach ($key in $result.Keys) { $started[$key] = $result[$key] }
        $started.state = 'running'
        $started.exitCode = $null
        $started.declaredArtifacts = [string[]]@()
        if ($suite) { $started.declaredArtifacts = [string[]]$suite.Artifacts }
        Write-RdpJson -Path "$jobDirectory\started.json" -Value $started
        if ($null -ne $suite) {
            if ($suite.DesktopProbe) {
                $probeDirectory = Join-Path $jobDirectory 'probe'
                [void][IO.Directory]::CreateDirectory($probeDirectory)
                $shell = Get-RdpPowerShell
                $probeScript = Join-Path $PSScriptRoot 'probe\Test-Desktop.ps1'
                $probeArgs = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-STA','-File',$probeScript)
                Invoke-RdpJobProcess $context $shell $probeArgs $PSScriptRoot @{} $probeDirectory $probeDirectory 'probeExitCode'
                if ($result.probeExitCode -ne 0) { throw "Desktop drawing/hit-test probe exited with $($result.probeExitCode). See probe logs." }
                $suite = Resolve-RdpBoundSuite $context $Config
            }
            Invoke-RdpJobProcess $context $suite.Executable $suite.Arguments $suite.WorkingDirectory $suite.Environment $output $jobDirectory 'processExitCode'
            if ($result.processExitCode -ne 0) {
                $result.state = 'testFailed'
                $result.exitCode = $result.processExitCode
                throw "Suite process exited with $($result.processExitCode)."
            }
        }
        $null = Assert-RdpLiveDesktop $request $JobId $identity $submission.Sid
        $result.state = 'passed'
        $result.exitCode = 0
    } catch { $result.error = $_.Exception.Message }
    try {
        if ($suite -and [IO.Directory]::Exists($output)) {
            try {
                $result.artifacts = @(Get-RdpJobArtifacts $output $suite.Artifacts)
                $missing = @($result.artifacts | Where-Object { !$_.present })
                if ($result.state -eq 'passed' -and $missing.Count) {
                    $result.state = 'testFailed'
                    $result.exitCode = 1
                    $result.error = 'Missing declared artifacts: ' + (($missing | ForEach-Object { $_.path }) -join ', ')
                }
            } catch {
                $result.error = "$($result.error) Artifact verification: $($_.Exception.Message)".Trim()
                if ($result.state -eq 'passed') { $result.state = 'environmentFailed'; $result.exitCode = 1 }
            }
        }
        $result.finished = [DateTime]::UtcNow.ToString('o')
        Write-RdpJson -Path "$jobDirectory\result.json" -Value $result
    } finally {
        $claim.Dispose()
        if ($desktopLock) { $desktopLock.Dispose() }
    }
    return $result.exitCode
}
