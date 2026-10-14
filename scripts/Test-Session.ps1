# Shared, read-only WTS discovery and fail-closed execution guard (Windows PowerShell 5.1).
# A station's display name and the current USERNAME environment variable are not identities.
function Initialize-IsolatedTestSessionApi {
    if ('FrameRai.TestSessionApi' -as [type]) { return }
    Add-Type -TypeDefinition '
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security.Principal;
namespace FrameRai {
    public sealed class TestSessionInfo {
        public int Id;
        public string UserName = "";
        public string Domain = "";
        public string Account = "";
        public string UserSid = "";
        public string StationName = "";
        public int State = -1;
        public int Protocol = -1;
        public string Error = "";
    }
    public static class TestSessionApi {
        [StructLayout(LayoutKind.Sequential)]
        private struct NativeSession {
            public int Id;
            public IntPtr StationName;
            public int State;
        }
        [DllImport("wtsapi32.dll", EntryPoint="WTSEnumerateSessionsW", ExactSpelling=true, CharSet=CharSet.Unicode, SetLastError=true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool Enumerate(IntPtr server, int reserved, int version, out IntPtr data, out int count);
        [DllImport("wtsapi32.dll", EntryPoint="WTSQuerySessionInformationW", ExactSpelling=true, CharSet=CharSet.Unicode, SetLastError=true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool Query(IntPtr server, int session, int information, out IntPtr data, out int bytes);
        [DllImport("wtsapi32.dll", ExactSpelling=true)]
        private static extern void WTSFreeMemory(IntPtr data);
        [DllImport("kernel32.dll", ExactSpelling=true)]
        private static extern uint WTSGetActiveConsoleSessionId();
        private static IntPtr Read(int session, int information, out int bytes) {
            IntPtr data;
            if (!Query(IntPtr.Zero, session, information, out data, out bytes))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "WTS query failed for session " + session + ", information " + information);
            if (data == IntPtr.Zero || bytes <= 0) {
                if (data != IntPtr.Zero) WTSFreeMemory(data);
                throw new InvalidOperationException("WTS query returned an empty buffer for session " + session);
            }
            return data;
        }
        private static string ReadString(int session, int information) {
            int bytes; IntPtr data = Read(session, information, out bytes);
            try {
                if (bytes < 2 || bytes % 2 != 0) throw new InvalidOperationException("Invalid WTS Unicode buffer");
                return Marshal.PtrToStringUni(data, bytes / 2).TrimEnd((char)0);
            } finally { WTSFreeMemory(data); }
        }
        private static int ReadNumber(int session, int information, bool shortValue) {
            int bytes; IntPtr data = Read(session, information, out bytes);
            try {
                if (bytes < (shortValue ? 2 : 4)) throw new InvalidOperationException("Invalid WTS numeric buffer");
                return shortValue ? (int)(ushort)Marshal.ReadInt16(data) : Marshal.ReadInt32(data);
            } finally { WTSFreeMemory(data); }
        }
        public static int ConsoleSessionId() {
            uint value = WTSGetActiveConsoleSessionId();
            if (value == UInt32.MaxValue) return -1; // Windows reports no attached console.
            if (value > Int32.MaxValue) throw new InvalidOperationException("Invalid console session ID");
            return (int)value;
        }
        public static TestSessionInfo[] Sessions() {
            IntPtr data; int count;
            if (!Enumerate(IntPtr.Zero, 0, 1, out data, out count))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "WTSEnumerateSessionsW failed");
            try {
                if (count < 0 || (count > 0 && data == IntPtr.Zero)) throw new InvalidOperationException("Invalid WTS session list");
                var result = new List<TestSessionInfo>();
                int size = Marshal.SizeOf(typeof(NativeSession));
                for (int index = 0; index < count; ++index) {
                    var native = (NativeSession)Marshal.PtrToStructure(IntPtr.Add(data, checked(index * size)), typeof(NativeSession));
                    var item = new TestSessionInfo { Id = native.Id, State = native.State,
                        StationName = Marshal.PtrToStringUni(native.StationName) ?? "" };
                    try {
                        item.UserName = ReadString(item.Id, 5); // WTSUserName
                        item.Domain = ReadString(item.Id, 7); // WTSDomainName
                        item.StationName = ReadString(item.Id, 6); // WTSWinStationName
                        item.State = ReadNumber(item.Id, 8, false); // WTSConnectState
                        item.Protocol = ReadNumber(item.Id, 16, true); // WTSClientProtocolType: 2 is RDP.
                        if (!String.IsNullOrWhiteSpace(item.UserName)) {
                            var account = String.IsNullOrWhiteSpace(item.Domain)
                                ? new NTAccount(item.UserName) : new NTAccount(item.Domain, item.UserName);
                            item.Account = account.Value;
                            item.UserSid = ((SecurityIdentifier)account.Translate(typeof(SecurityIdentifier))).Value;
                        }
                    } catch (Exception error) {
                        item.Error = error.Message; // This row cannot become a candidate.
                    }
                    result.Add(item);
                }
                return result.ToArray();
            } finally { if (data != IntPtr.Zero) WTSFreeMemory(data); }
        }
    }
}' -ErrorAction Stop
}

function Get-IsolatedTestSessions {
    Initialize-IsolatedTestSessionApi
    [FrameRai.TestSessionApi]::Sessions()
}

function Get-IsolatedConsoleSessionId {
    Initialize-IsolatedTestSessionApi
    [FrameRai.TestSessionApi]::ConsoleSessionId()
}

function Test-IsolatedSessionSid {
    param([AllowNull()][string]$Value)
    if ([string]::IsNullOrWhiteSpace($Value)) { return $false }
    try { return ([Security.Principal.SecurityIdentifier]::new($Value).Value -eq $Value) }
    catch { return $false }
}

function Test-IsolatedInteger {
    param([AllowNull()]$Value)
    return ($Value -is [int] -or $Value -is [long] -or $Value -is [short] -or $Value -is [byte])
}

function Select-IsolatedTestSession {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory=$true)][AllowEmptyCollection()][object[]]$Sessions,
        [Parameter(Mandatory=$true)][int]$OriginSessionId,
        [Parameter(Mandatory=$true)][int]$ConsoleSessionId,
        [int]$SessionId = -1,
        [string]$User = ''
    )
    if ($OriginSessionId -lt 0 -or $ConsoleSessionId -lt -1 -or $SessionId -lt -1) {
        throw 'Invalid session selection context. No tests were started.'
    }
    $taskFilter = $User.Trim()
    $taskFilterKind = if ($taskFilter -match '^S-') { 'Sid' } elseif ($taskFilter.Contains('\')) { 'Account' } else { 'UserName' }
    if ($taskFilterKind -eq 'Sid' -and -not (Test-IsolatedSessionSid $taskFilter)) {
        throw 'Invalid SID selector. No tests were started.'
    }
    $taskCandidates = @($Sessions | Where-Object {
        $taskItem = $_
        $taskShape = $null -ne $taskItem -and
            (Test-IsolatedInteger $taskItem.Id) -and (Test-IsolatedInteger $taskItem.State) -and
            (Test-IsolatedInteger $taskItem.Protocol) -and
            $null -ne $taskItem.PSObject.Properties['Error'] -and $taskItem.Error -is [string] -and
            -not [string]::IsNullOrWhiteSpace([string]$taskItem.UserName) -and
            -not [string]::IsNullOrWhiteSpace([string]$taskItem.Account)
        $taskSafe = $taskShape -and [string]::IsNullOrEmpty([string]$taskItem.Error) -and
            $taskItem.Id -gt 0 -and $taskItem.Id -ne $OriginSessionId -and
            $taskItem.Id -ne $ConsoleSessionId -and $taskItem.State -eq 0 -and
            $taskItem.Protocol -eq 2 -and (Test-IsolatedSessionSid $taskItem.UserSid)
        $taskMatch = $taskFilter.Length -eq 0 -or
            ($taskFilterKind -eq 'Sid' -and $taskItem.UserSid -eq $taskFilter) -or
            ($taskFilterKind -eq 'Account' -and $taskItem.Account -eq $taskFilter) -or
            ($taskFilterKind -eq 'UserName' -and $taskItem.UserName -eq $taskFilter)
        $taskSafe -and $taskMatch -and ($SessionId -eq -1 -or $taskItem.Id -eq $SessionId)
    })
    if ($taskCandidates.Count -ne 1) {
        throw "Expected exactly one active isolated RDP session; found $($taskCandidates.Count). Origin, console, Session 0 and unverifiable sessions are not eligible. Use -SessionId or -User when several safe sessions exist. No tests were started."
    }
    return $taskCandidates[0]
}

# Pure validation seam for safety regression; production callers use the wrapper below.
function Assert-IsolatedTestContext {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory=$true)]$Context,
        [Parameter(Mandatory=$true)][string]$JobId,
        [Parameter(Mandatory=$true)][AllowEmptyCollection()][object[]]$Sessions,
        [Parameter(Mandatory=$true)][int]$CurrentSessionId,
        [Parameter(Mandatory=$true)][string]$CurrentUserSid,
        [Parameter(Mandatory=$true)][string]$CurrentAccount,
        [Parameter(Mandatory=$true)][int]$ConsoleSessionId
    )
    foreach ($taskField in @('schemaVersion','id','mode','originSessionId','targetSessionId','targetUserSid','targetAccount')) {
        if ($null -eq $Context.PSObject.Properties[$taskField] -or $null -eq $Context.$taskField) {
            throw "Isolated test context is missing $taskField. No tests were started."
        }
    }
    if (-not (Test-IsolatedInteger $Context.schemaVersion) -or $Context.schemaVersion -ne 1 -or
        -not (Test-IsolatedInteger $Context.originSessionId) -or -not (Test-IsolatedInteger $Context.targetSessionId) -or
        $Context.mode -isnot [string] -or [string]::IsNullOrWhiteSpace($Context.mode) -or
        $Context.targetAccount -isnot [string] -or [string]::IsNullOrWhiteSpace($Context.targetAccount)) {
        throw 'Invalid isolated test context fields. No tests were started.'
    }
    $taskExpectedGuid = [guid]::Empty
    $taskActualGuid = [guid]::Empty
    if (-not [guid]::TryParse([string]$Context.id,[ref]$taskExpectedGuid) -or
        -not [guid]::TryParse($JobId,[ref]$taskActualGuid) -or
        $taskExpectedGuid -eq [guid]::Empty -or $taskExpectedGuid -ne $taskActualGuid) {
        throw 'Isolated test job ID does not match its request. No tests were started.'
    }
    if (-not (Test-IsolatedSessionSid $Context.targetUserSid) -or
        -not (Test-IsolatedSessionSid $CurrentUserSid) -or
        $CurrentSessionId -ne $Context.targetSessionId -or $CurrentUserSid -ne $Context.targetUserSid -or
        $CurrentAccount -ne $Context.targetAccount) {
        throw 'The current process identity/session does not match the isolated test request. No tests were started.'
    }
    $taskSession = Select-IsolatedTestSession -Sessions $Sessions -OriginSessionId $Context.originSessionId `
        -ConsoleSessionId $ConsoleSessionId -SessionId $Context.targetSessionId -User $Context.targetUserSid
    if ($taskSession.Account -ne $Context.targetAccount) {
        throw 'Live WTS account does not match the isolated test request. No tests were started.'
    }
    return $taskSession
}

function Assert-IsolatedTestSession {
    [CmdletBinding()]
    param()
    $taskContextPath = [Environment]::GetEnvironmentVariable('FRAMERAI_TEST_CONTEXT','Process')
    $taskJobId = [Environment]::GetEnvironmentVariable('FRAMERAI_TEST_JOB_ID','Process')
    if ([string]::IsNullOrWhiteSpace($taskContextPath) -or [string]::IsNullOrWhiteSpace($taskJobId)) {
        throw 'Run through the isolated test dispatcher with its job context. No tests were started.'
    }
    if (-not [IO.Path]::IsPathRooted($taskContextPath) -or -not [IO.File]::Exists($taskContextPath)) {
        throw 'The isolated test context must be an existing absolute file path. No tests were started.'
    }
    $taskContext = Get-Content -LiteralPath $taskContextPath -Raw -Encoding UTF8 -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
    $taskIdentity = [Security.Principal.WindowsIdentity]::GetCurrent()
    try {
        $taskSessionId = [Diagnostics.Process]::GetCurrentProcess().SessionId
        return Assert-IsolatedTestContext -Context $taskContext -JobId $taskJobId `
            -Sessions @(Get-IsolatedTestSessions) -CurrentSessionId $taskSessionId `
            -CurrentUserSid $taskIdentity.User.Value -CurrentAccount $taskIdentity.Name `
            -ConsoleSessionId (Get-IsolatedConsoleSessionId)
    } finally { $taskIdentity.Dispose() }
}
