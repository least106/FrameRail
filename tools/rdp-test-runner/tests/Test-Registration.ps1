# Exercise the installed CLI and registration using a private temporary registry.
# Every CLI run below either queries synthetic job records or rejects input before scheduling.
$ErrorActionPreference = 'Stop'
$runner = Split-Path $PSScriptRoot -Parent
. "$runner\Common.ps1"
. "$runner\WorkerSupport.ps1"
$root = Join-Path ([IO.Path]::GetTempPath()) ('rdp-registration-' + [guid]::NewGuid().ToString('N'))
$source = Join-Path $root 'source'
$install = Join-Path $root 'installation'
$manifest = Join-Path $source 'desktop-tests.json'
$register = Join-Path $install 'Register-Project.ps1'
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$otherSid = 'S-1-5-21-1-2-3-9999'
$config = [ordered]@{ version=1; stateRoot=(Join-Path $install 'state'); registryRoot=(Join-Path $install 'registry')
    snapshotRoot=(Join-Path $install 'snapshots'); targetSid=$sid; submitterSids=@($sid, $otherSid); taskName='UnusedByThisTest' }
$inbox = Join-Path $config.stateRoot "inbox\$sid"
$shell = Get-RdpPowerShell
$checks = 0
function Require($Condition, [string]$Message) { if (!$Condition) { throw $Message } }
function Rejected([scriptblock]$Action, [string]$Message) {
    try { $null = & $Action }
    catch { if ($_.Exception.Message -like $Message) { return }; throw }
    throw "Expected rejection matching $Message"
}
function Check([string]$Name, [scriptblock]$Action) { & $Action; $script:checks++; Write-Output "PASS $Name" }
function New-Manifest {
    [ordered]@{version=1; project='reg-test'; suites=@{smoke=[ordered]@{
        executable='suite.ps1'; arguments=@('--label','base'); workingDirectory='.'; timeoutSeconds=30
        argumentOverrides=@{label=@{index=1; values=@('base','safe value')}}; environment=@{DATA='{snapshot}'}
        artifacts=@('result.json'); fingerprints=@('suite.ps1')
    }}}
}
function Save-TestManifest($Value) {
    [IO.File]::WriteAllText($manifest, (ConvertTo-Json -Depth 10 -InputObject $Value))
}
function Call-Cli([string[]]$Tokens, [int]$Expected) {
    $ErrorActionPreference = 'Continue'
    $lines = @(& $shell -NoProfile -NonInteractive -File "$install\rdp-test.ps1" @Tokens 2>&1)
    $code = $LASTEXITCODE
    $content = ($lines | ForEach-Object { $_.ToString() }) -join [Environment]::NewLine
    if ($code -ne $Expected) { throw "Unexpected CLI exit $code for '$($Tokens -join ' ')': $content" }
    return $content
}
try {
    foreach ($dir in $source, $install, $config.registryRoot, $config.snapshotRoot, $inbox, (Join-Path $config.stateRoot 'jobs')) {
        [void][IO.Directory]::CreateDirectory($dir)
    }
    foreach ($scriptName in @('Common.ps1','Session.ps1','Register-Project.ps1','rdp-test.ps1')) {
        [IO.File]::Copy((Join-Path $runner $scriptName), (Join-Path $install $scriptName))
    }
    Write-RdpJson (Join-Path $install 'runner.json') $config
    [IO.File]::WriteAllText((Join-Path $source 'suite.ps1'), 'throw "This fixture must never execute"')
    [void][IO.Directory]::CreateDirectory((Join-Path $source 'nested\empty'))
    [IO.File]::WriteAllText((Join-Path $source 'nested\fixture.txt'), 'immutable test evidence')
    Save-TestManifest (New-Manifest)
    Check 'register an immutable snapshot; resolve only an allowed argv substitution' {
        $old = (& $register -Manifest $manifest -Submitter $sid) | ConvertFrom-Json
        $script:first = $old
        Require ($old.snapshot -cmatch '^[a-f0-9]{64}$' -and $old.snapshotRoot -ne $source) 'Registration failed to pin a copied snapshot.'
        $suite = Resolve-RdpSuite $config 'reg-test' 'smoke' $sid ([pscustomobject]@{label='safe value'})
        Require ($suite.Snapshot -ceq $old.snapshot -and $suite.Arguments[-1] -ceq 'safe value' -and
            $suite.Environment.DATA -ceq $old.snapshotRoot) 'Suite resolution lost the snapshot or argument boundary.'
        Rejected { & $register -Manifest $manifest -Submitter $sid } '*Use -Replace*'
        Rejected { Resolve-RdpSuite $config 'reg-test' 'smoke' $otherSid } '*not registered*'
        Rejected { Resolve-RdpSuite $config 'reg-test' 'smoke' $sid ([pscustomobject]@{label='unlisted'}) } '*Unregistered override*'
        Rejected { Resolve-RdpSuite $config 'reg-test' 'smoke' $sid ([pscustomobject]@{x='base'}) } '*Unregistered override*'
    }
    Check 'invalid replacements cannot change the active registration' {
        $recordPath = Join-Path $config.registryRoot 'reg-test.json'
        $oldRecord = [IO.File]::ReadAllText($recordPath)
        $before = @([IO.Directory]::GetDirectories($config.snapshotRoot))
        foreach ($field in @('executable','workingDirectory','artifacts','fingerprints')) {
            $bad = New-Manifest
            if ($field -in @('artifacts','fingerprints')) { $bad.suites.smoke[$field] = @('..\outside') }
            else { $bad.suites.smoke[$field] = '..\outside' }
            Save-TestManifest $bad
            Rejected { & $register -Manifest $manifest -Submitter $sid -Replace } '*relative path*'
        }
        $bad = New-Manifest
        $bad.suites.smoke.argumentOverrides.alt = @{index=1;values=@('base')}
        Save-TestManifest $bad
        Rejected { & $register -Manifest $manifest -Submitter $sid -Replace } '*override index*'
        $bad = New-Manifest
        $bad.suites.smoke.environment.RDP_TEST_OUTPUT = 'outside'
        Save-TestManifest $bad
        Rejected { & $register -Manifest $manifest -Submitter $sid -Replace } '*environment entry*'
        Require ([IO.File]::ReadAllText($recordPath) -ceq $oldRecord) 'A rejected replacement changed the record.'
        $after = @([IO.Directory]::GetDirectories($config.snapshotRoot))
        Require ($after.Count -eq $before.Count -and $after -contains $first.snapshotRoot) 'Failed registration left an unpublished snapshot.'
        Save-TestManifest (New-Manifest)
    }
    Check 'reject source junctions without traversing their targets or retaining a stage' {
        $outside = Join-Path $root 'outside-source'
        [void][IO.Directory]::CreateDirectory($outside)
        $sentinel = Join-Path $outside 'sentinel'
        [IO.File]::WriteAllText($sentinel,'preserve')
        $junction = Join-Path $source 'linked'
        $null = New-Item -ItemType Junction -Path $junction -Target $outside
        try {
            Rejected { & $register -Manifest $manifest -Submitter $sid -Replace } '*contains a link*'
            Require ([IO.File]::ReadAllText($sentinel) -ceq 'preserve') 'External file changed during registration.'
            Require (@([IO.Directory]::GetDirectories($config.snapshotRoot)).Count -eq 1) 'Rejected link left a stage.'
        } finally { [IO.Directory]::Delete($junction,$false) }
    }
    Check 'replace registration atomically and refuse a request bound to the old snapshot' {
        [IO.File]::AppendAllText((Join-Path $source 'suite.ps1'), [Environment]::NewLine + '# version two')
        $current = (& $register -Manifest $manifest -Submitter $sid -Replace) | ConvertFrom-Json
        Require ($current.snapshot -cne $first.snapshot -and $current.snapshotRoot -ine $first.snapshotRoot -and
            (Get-RdpSnapshotId $first.snapshotRoot) -ceq $first.snapshot) 'Registration mutated or lost the old snapshot.'
        $request = [pscustomobject]@{project='reg-test';suite='smoke';snapshot=$first.snapshot;allowCurrent=$false;overrides=[pscustomobject]@{}}
        $context = [pscustomobject]@{SubmitterSid=$sid;Request=$request}
        Rejected { Resolve-RdpBoundSuite $context $config } '*snapshot differs*'
        $request.snapshot = $current.snapshot
        $suite = Resolve-RdpBoundSuite $context $config
        Require ($suite.Snapshot -ceq $current.snapshot) 'Newly registered suite failed to bind.'
        [IO.File]::AppendAllText((Join-Path $current.snapshotRoot 'suite.ps1'), '# wrong')
        Rejected { Resolve-RdpBoundSuite $context $config } '*changed on disk*'
    }
    Check 'CLI rejects duplicate options and a manifest substitution before any submission' {
        $cliError = Call-Cli @('run','--project','reg-test','--suite','smoke','--set','label=base','--set','label=base') 1
        Require ($cliError -like '*unique --set*') 'Repeated override accepted.'
        $cliError = Call-Cli @('run','--project','reg-test','--suite','smoke','--session','5','--session','5') 1
        Require ($cliError -like '*Duplicate option*') 'Repeated session option accepted.'
        $bad = New-Manifest
        $bad.suites.smoke.timeoutSeconds = 31
        Save-TestManifest $bad
        $cliError = Call-Cli @('run','--project',$manifest,'--suite','smoke') 1
        Require ($cliError -like '*differs from the registered copy*') 'Caller substituted an unregistered manifest.'
        Require (@([IO.Directory]::EnumerateFiles($inbox)).Count -eq 0) 'Rejected options submitted a task.'
    }
    Check 'CLI recovers a bound terminal result and refuses a mismatched or foreign job' {
        $id = [guid]::NewGuid().ToString('N')
        $request = [ordered]@{id=$id;mode='run';originSessionId=501;targetSessionId=502;targetUserSid=$sid
            targetAccount='sample';project='reg-test';suite='smoke';snapshot=$first.snapshot}
        Write-RdpJson (Join-Path $inbox "$id.json") $request
        $dir = Join-Path $config.stateRoot "jobs\$id"
        [void][IO.Directory]::CreateDirectory($dir)
        $result = [ordered]@{id=$id;state='testFailed';exitCode=17;mode='run';originSessionId=501;session=502;userSid=$sid
            account='sample';submitterSid=$sid;project='reg-test';suite='smoke';snapshot=$first.snapshot}
        $path = Join-Path $dir 'result.json'
        Write-RdpJson $path $result
        $status = Call-Cli @('status',$id) 17 | ConvertFrom-Json
        Require ($status.id -ceq $id -and $status.jobDirectory -ceq $dir) 'Status failed to reconnect to the published terminal result.'
        foreach ($case in @(@('session',5),@('id','wrong'),@('snapshot','wrong'),@('submitterSid',$otherSid),@('exitCode',0))) {
            $previous = $result[$case[0]]
            $result[$case[0]] = $case[1]
            [IO.File]::WriteAllText($path,(ConvertTo-Json $result))
            $mismatch = Call-Cli @('status',$id) 1
            Require ($mismatch -like '*binding mismatch*') "CLI accepted a forged result field: $($case[0])"
            $result[$case[0]] = $previous
        }
        $mismatch = Call-Cli @('status','..\other') 1
        Require ($mismatch -like '*canonical job ID*') 'Invalid status ID accepted.'
        $null = Call-Cli @('cancel',([guid]::NewGuid().ToString('N'))) 1
        Require (@([IO.Directory]::EnumerateFiles($inbox,'*.cancel')).Count -eq 0) 'Unknown job created a cancellation marker.'
    }
    Write-Output "$checks registration and CLI test groups passed."
} finally {
    $ownedPath = [IO.Path]::GetFullPath($root)
    $tempDirectory = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    if ([IO.Path]::GetDirectoryName($ownedPath) -ieq $tempDirectory -and
        [IO.Path]::GetFileName($ownedPath) -match '^rdp-registration-[0-9a-f]{32}$' -and [IO.Directory]::Exists($ownedPath)) {
        Remove-Item -LiteralPath $ownedPath -Recurse -Force
    }
}
