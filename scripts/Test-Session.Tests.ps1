# Pure safety checks: no GUI, media, scheduled task, account or system mutation.
[CmdletBinding()]
param([switch]$IncludeLiveReadOnly)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Test-Session.ps1"
$taskPassed = 0
function Assert-True([bool]$Condition,[string]$Message) { if (-not $Condition) { throw $Message } }
function Assert-Rejected([scriptblock]$Action) {
    $taskRejected = $false
    try { & $Action | Out-Null } catch { $taskRejected = $true }
    Assert-True $taskRejected 'An unsafe or invalid session was accepted.'
}
function Test-Case([string]$Name,[scriptblock]$Action) {
    & $Action
    $script:taskPassed++
    Write-Output "PASS $Name"
}
function New-TestSession([int]$Id=4,[string]$UserName='least',[string]$Domain='TESTPC',[string]$Sid='S-1-5-21-100-200-300-1001') {
    [pscustomobject]@{Id=$Id;UserName=$UserName;Domain=$Domain;Account=($Domain+'\'+$UserName);UserSid=$Sid;StationName='not-an-RDP-name';State=0;Protocol=2;Error=''}
}
function New-TestContext {
    [pscustomobject]@{schemaVersion=1;id='734aed7b-db60-4d11-bf2c-1a572c391f66';mode='Probe';originSessionId=1;targetSessionId=4;targetUserSid='S-1-5-21-100-200-300-1001';targetAccount='TESTPC\least'}
}
function Assert-TestContext($Context=(New-TestContext),[object[]]$Sessions=@((New-TestSession)),[string]$JobId='734aed7bdb604d11bf2c1a572c391f66',[int]$CurrentSessionId=4,[string]$CurrentSid='S-1-5-21-100-200-300-1001',[string]$CurrentAccount='TESTPC\least',[int]$ConsoleSessionId=1) {
    Assert-IsolatedTestContext -Context $Context -JobId $JobId -Sessions $Sessions -CurrentSessionId $CurrentSessionId -CurrentUserSid $CurrentSid -CurrentAccount $CurrentAccount -ConsoleSessionId $ConsoleSessionId
}

Test-Case 'Protocol selects non-RDP station name and same account on a separate session' {
    $taskOrigin=New-TestSession -Id 1
    $taskSelected=Select-IsolatedTestSession -Sessions @($taskOrigin,(New-TestSession)) -OriginSessionId 1 -ConsoleSessionId 1
    Assert-True ($taskSelected.Id -eq 4) 'The safe same-account RDP session was not selected.'
}
Test-Case 'Legacy dedicated account remains eligible' {
    $taskSelected=Select-IsolatedTestSession -Sessions @((New-TestSession -UserName 'FrameRaiTest' -Sid 'S-1-5-21-100-200-300-1002')) -OriginSessionId 1 -ConsoleSessionId 1
    Assert-True ($taskSelected.UserName -eq 'FrameRaiTest') 'Dedicated account rejected.'
}
Test-Case 'Session selector disambiguates safe sessions' {
    $taskSelected=Select-IsolatedTestSession -Sessions @((New-TestSession),(New-TestSession -Id 5)) -OriginSessionId 1 -ConsoleSessionId 1 -SessionId 5
    Assert-True ($taskSelected.Id -eq 5) 'Explicit safe selection failed.'
}
Test-Case 'SID selector disambiguates users' {
    $taskSelected=Select-IsolatedTestSession -Sessions @((New-TestSession),(New-TestSession -Id 5 -Sid 'S-1-5-21-100-200-300-1002' -UserName 'other')) -OriginSessionId 1 -ConsoleSessionId 1 -User 'S-1-5-21-100-200-300-1002'
    Assert-True ($taskSelected.Id -eq 5) 'SID selection failed.'
}
Test-Case 'Qualified account selector is case-insensitive' {
    $taskSelected=Select-IsolatedTestSession -Sessions @((New-TestSession),(New-TestSession -Id 5 -Domain 'OTHERPC' -Sid 'S-1-5-21-400-500-600-1001')) -OriginSessionId 1 -ConsoleSessionId 1 -User 'testpc\LEAST'
    Assert-True ($taskSelected.Id -eq 4) 'Qualified account selection failed.'
}
Test-Case 'Bare user selector can identify unique user' {
    $taskSelected=Select-IsolatedTestSession -Sessions @((New-TestSession),(New-TestSession -Id 5 -UserName 'other')) -OriginSessionId 1 -ConsoleSessionId 1 -User 'least'
    Assert-True ($taskSelected.Id -eq 4) 'Bare user selection failed.'
}
Test-Case 'Bare user and SID remain ambiguous across sessions' {
    $taskSessions=@((New-TestSession),(New-TestSession -Id 5))
    Assert-Rejected { Select-IsolatedTestSession -Sessions $taskSessions -OriginSessionId 1 -ConsoleSessionId 1 -User 'least' }
    Assert-Rejected { Select-IsolatedTestSession -Sessions $taskSessions -OriginSessionId 1 -ConsoleSessionId 1 -User 'S-1-5-21-100-200-300-1001' }
}
Test-Case 'Multiple safe sessions require a selector' {
    Assert-Rejected { Select-IsolatedTestSession -Sessions @((New-TestSession),(New-TestSession -Id 5)) -OriginSessionId 1 -ConsoleSessionId 1 }
}
Test-Case 'Invalid explicit SID selector fails' {
    Assert-Rejected { Select-IsolatedTestSession -Sessions @((New-TestSession)) -OriginSessionId 1 -ConsoleSessionId 1 -User 'S-not-a-sid' }
}
Test-Case 'No candidates fails closed' {
    Assert-Rejected { Select-IsolatedTestSession -Sessions @() -OriginSessionId 1 -ConsoleSessionId 1 }
}
foreach ($taskUnsafe in @('SessionZero','Origin','Console','Disconnected','NotRDP','MissingSid','InvalidSid','QueryError','MissingState','MissingProtocol','MissingError','NullError','MissingUser')) {
    Test-Case "Reject unsafe session, including explicit selector: $taskUnsafe" {
        $taskRow=New-TestSession
        switch ($taskUnsafe) {
            'SessionZero' { $taskRow.Id=0 }
            'Origin' { $taskRow.Id=1 }
            'Console' { $taskRow.Id=2 }
            'Disconnected' { $taskRow.State=4 }
            'NotRDP' { $taskRow.Protocol=0;$taskRow.StationName='RDP-Tcp#8' }
            'MissingSid' { $taskRow.UserSid='' }
            'InvalidSid' { $taskRow.UserSid='not-a-sid' }
            'QueryError' { $taskRow.Error='WTS query failed: access denied' }
            'MissingState' { $taskRow.PSObject.Properties.Remove('State') }
            'MissingProtocol' { $taskRow.PSObject.Properties.Remove('Protocol') }
            'MissingError' { $taskRow.PSObject.Properties.Remove('Error') }
            'NullError' { $taskRow.Error=$null }
            'MissingUser' { $taskRow.UserName='' }
        }
        Assert-Rejected { Select-IsolatedTestSession -Sessions @($taskRow) -OriginSessionId 1 -ConsoleSessionId 2 }
        Assert-Rejected { Select-IsolatedTestSession -Sessions @($taskRow) -OriginSessionId 1 -ConsoleSessionId 2 -SessionId $taskRow.Id }
    }
}
Test-Case 'No attached console is explicit and allowed' {
    Assert-True ((Select-IsolatedTestSession -Sessions @((New-TestSession)) -OriginSessionId 1 -ConsoleSessionId -1).Id -eq 4) 'No-console sentinel rejected.'
    Assert-Rejected { Select-IsolatedTestSession -Sessions @((New-TestSession)) -OriginSessionId 1 -ConsoleSessionId -2 }
}
Test-Case 'Matching job GUID with alternate formatting and matching identity succeeds' {
    Assert-True ((Assert-TestContext).Id -eq 4) 'Matching context rejected.'
}
Test-Case 'Context supports legacy account' {
    $taskContext=New-TestContext;$taskContext.targetAccount='TESTPC\FrameRaiTest'
    Assert-True ((Assert-TestContext -Context $taskContext -Sessions @((New-TestSession -UserName 'FrameRaiTest')) -CurrentAccount 'TESTPC\FrameRaiTest').Id -eq 4) 'Legacy context rejected.'
}
Test-Case 'Current process session mismatch fails' { Assert-Rejected { Assert-TestContext -CurrentSessionId 1 } }
Test-Case 'Current identity SID mismatch fails' { Assert-Rejected { Assert-TestContext -CurrentSid 'S-1-5-21-100-200-300-1002' } }
Test-Case 'Current identity account mismatch fails' { Assert-Rejected { Assert-TestContext -CurrentAccount 'TESTPC\other' } }
Test-Case 'Job ID mismatch or malformed ID fails' {
    Assert-Rejected { Assert-TestContext -JobId '734aed7b-db60-4d11-bf2c-1a572c391f67' }
    Assert-Rejected { Assert-TestContext -JobId 'invalid' }
    $taskContext=New-TestContext;$taskContext.id=[guid]::Empty.ToString()
    Assert-Rejected { Assert-TestContext -Context $taskContext -JobId ([guid]::Empty.ToString()) }
}
Test-Case 'Reused target session with another SID fails' {
    Assert-Rejected { Assert-TestContext -Sessions @((New-TestSession -Sid 'S-1-5-21-100-200-300-1002')) }
}
Test-Case 'Live target becomes console, disconnected, or query failure' {
    Assert-Rejected { Assert-TestContext -ConsoleSessionId 4 }
    $taskRow=New-TestSession;$taskRow.State=4
    Assert-Rejected { Assert-TestContext -Sessions @($taskRow) }
    $taskRow=New-TestSession;$taskRow.Error='WTS query failure'
    Assert-Rejected { Assert-TestContext -Sessions @($taskRow) }
}
Test-Case 'Context cannot name origin or Session 0 as target' {
    $taskContext=New-TestContext;$taskContext.originSessionId=4
    Assert-Rejected { Assert-TestContext -Context $taskContext }
    $taskContext=New-TestContext;$taskContext.targetSessionId=0
    Assert-Rejected { Assert-TestContext -Context $taskContext -CurrentSessionId 0 -Sessions @((New-TestSession -Id 0)) }
}
foreach ($taskMissing in @('schemaVersion','id','mode','originSessionId','targetSessionId','targetUserSid','targetAccount')) {
    Test-Case "Missing context field fails: $taskMissing" {
        $taskContext=New-TestContext;$taskContext.PSObject.Properties.Remove($taskMissing)
        Assert-Rejected { Assert-TestContext -Context $taskContext }
    }
}
Test-Case 'Wrong schema, invalid SID, noninteger session and empty mode fail' {
    $taskContext=New-TestContext;$taskContext.schemaVersion=2;Assert-Rejected { Assert-TestContext -Context $taskContext }
    $taskContext=New-TestContext;$taskContext.targetUserSid='not-a-sid';Assert-Rejected { Assert-TestContext -Context $taskContext }
    $taskContext=New-TestContext;$taskContext.targetSessionId='4';Assert-Rejected { Assert-TestContext -Context $taskContext }
    $taskContext=New-TestContext;$taskContext.mode='';Assert-Rejected { Assert-TestContext -Context $taskContext }
    $taskContext=New-TestContext;$taskContext.mode=@('Probe','Full');Assert-Rejected { Assert-TestContext -Context $taskContext }
}
Test-Case 'Production guard rejects missing context and relative context path before querying WTS' {
    $taskOldContext=$env:FRAMERAI_TEST_CONTEXT;$taskOldJob=$env:FRAMERAI_TEST_JOB_ID
    try {
        $env:FRAMERAI_TEST_CONTEXT=$null;$env:FRAMERAI_TEST_JOB_ID=$null
        Assert-Rejected { Assert-IsolatedTestSession }
        $env:FRAMERAI_TEST_CONTEXT='request.json';$env:FRAMERAI_TEST_JOB_ID='734aed7bdb604d11bf2c1a572c391f66'
        Assert-Rejected { Assert-IsolatedTestSession }
    } finally { $env:FRAMERAI_TEST_CONTEXT=$taskOldContext;$env:FRAMERAI_TEST_JOB_ID=$taskOldJob }
}
Test-Case 'Production guard propagates WTS enumeration failure' {
    $taskPath=[IO.Path]::GetTempFileName()
    $taskOldContext=$env:FRAMERAI_TEST_CONTEXT;$taskOldJob=$env:FRAMERAI_TEST_JOB_ID
    try {
        New-TestContext | ConvertTo-Json | Set-Content -LiteralPath $taskPath -Encoding UTF8
        $env:FRAMERAI_TEST_CONTEXT=$taskPath;$env:FRAMERAI_TEST_JOB_ID='734aed7bdb604d11bf2c1a572c391f66'
        function Get-IsolatedTestSessions { throw 'Injected WTS enumeration failure' }
        $taskMessage=''
        try { Assert-IsolatedTestSession | Out-Null } catch { $taskMessage=$_.Exception.Message }
        Assert-True ($taskMessage -like '*Injected WTS enumeration failure*') 'Enumeration failure was swallowed.'
    } finally {
        Remove-Item -LiteralPath $taskPath -Force
        $env:FRAMERAI_TEST_CONTEXT=$taskOldContext;$env:FRAMERAI_TEST_JOB_ID=$taskOldJob
    }
}
if ($IncludeLiveReadOnly) {
    Test-Case 'Real Windows API can compile and enumerate without launching tests' {
        $taskLive=@(Get-IsolatedTestSessions)
        $taskConsole=Get-IsolatedConsoleSessionId
        Assert-True ($taskConsole -ge -1) 'Invalid live console result.'
        $taskCurrent=[Diagnostics.Process]::GetCurrentProcess().SessionId
        $taskCurrentRows=@($taskLive | Where-Object { $_.Id -eq $taskCurrent })
        Assert-True ($taskCurrentRows.Count -eq 1) 'Current process session not enumerated.'
        Write-Output ('Read-only WTS sessions: '+($taskLive | ConvertTo-Json -Compress))
    }
}
Write-Output "Session safety checks passed: $taskPassed; no GUI/media processes were launched."
