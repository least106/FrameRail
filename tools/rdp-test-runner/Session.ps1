# Shared, read-only WTS discovery and fail-closed execution guard (Windows PowerShell 5.1).
# A station's display name and the current USERNAME environment variable are not identities.
function Initialize-IsolatedTestSessionApi {
    if ('RdpTest.TestSessionApi' -as [type]) { return }
    Add-Type -TypeDefinition '
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security.Principal;
namespace RdpTest {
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
        [DllImport("user32.dll", SetLastError=true)]
        private static extern IntPtr OpenInputDesktop(uint flags, bool inherit, uint access);
        [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
        private static extern bool GetUserObjectInformation(IntPtr handle, int index,
            System.Text.StringBuilder value, int bytes, out int required);
        [DllImport("user32.dll")]
        private static extern bool CloseDesktop(IntPtr handle);
        public static string InputDesktop() {
            var desktop = OpenInputDesktop(0, false, 1); // DESKTOP_READOBJECTS
            if (desktop == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Cannot open the input desktop; check that the target RDP desktop is unlocked");
            try {
                var name = new System.Text.StringBuilder(256);
                int required;
                if (!GetUserObjectInformation(desktop, 2, name, name.Capacity * 2, out required))
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "Cannot identify the input desktop");
                return name.ToString();
            } finally { CloseDesktop(desktop); }
        }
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
    [RdpTest.TestSessionApi]::Sessions()
}

function Get-IsolatedConsoleSessionId {
    Initialize-IsolatedTestSessionApi
    [RdpTest.TestSessionApi]::ConsoleSessionId()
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
        [string]$User = '',
        [switch]$AllowCurrent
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
            $taskItem.Id -gt 0 -and ($taskItem.Id -ne $OriginSessionId -or
                ($AllowCurrent -and $SessionId -eq $OriginSessionId)) -and
            $taskItem.Id -ne $ConsoleSessionId -and $taskItem.State -eq 0 -and
            $taskItem.Protocol -eq 2 -and (Test-IsolatedSessionSid $taskItem.UserSid)
        $taskMatch = $taskFilter.Length -eq 0 -or
            ($taskFilterKind -eq 'Sid' -and $taskItem.UserSid -eq $taskFilter) -or
            ($taskFilterKind -eq 'Account' -and $taskItem.Account -eq $taskFilter) -or
            ($taskFilterKind -eq 'UserName' -and $taskItem.UserName -eq $taskFilter)
        $taskSafe -and $taskMatch -and ($SessionId -eq -1 -or $taskItem.Id -eq $SessionId)
    })
    if ($taskCandidates.Count -ne 1) {
        if ($taskCandidates.Count -gt 1) {
            $choices = ($taskCandidates | ForEach-Object { "$($_.Id) ($($_.Account))" }) -join ', '
            throw "Several active RDP sessions match: $choices. Select a session ID."
        }
        $rows = ($Sessions | ForEach-Object {
            "id=$($_.Id) state=$($_.State) protocol=$($_.Protocol) account=$($_.Account) error=$($_.Error)"
        }) -join ', '
        throw "No eligible active RDP session (origin=$OriginSessionId console=$ConsoleSessionId requested=$SessionId user=$User). Observed: $rows"
    }
    return $taskCandidates[0]
}

function Get-RdpExecutionIdentity {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    try {
        $principal = [Security.Principal.WindowsPrincipal]::new($identity)
        [pscustomobject]@{
            Session = [Diagnostics.Process]::GetCurrentProcess().SessionId
            UserSid = $identity.User.Value
            Account = $identity.Name
            Elevated = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
        }
    } finally { $identity.Dispose() }
}

function Assert-RdpBinding {
    param($Request, [string]$JobId, $Identity, [string]$SubmitterSid)
    if ($JobId -cnotmatch '^[0-9a-f]{32}$' -or $JobId -eq [guid]::Empty.ToString('N') -or
        $Request.id -isnot [string] -or $Request.id -cne $JobId) {
        throw 'The job ID supplied by Task Scheduler differs from the request ID.'
    }
    if (!(Test-IsolatedInteger $Request.version) -or $Request.version -ne 1 -or
        $Request.mode -isnot [string] -or $Request.mode -cnotin @('probe','run') -or
        !(Test-IsolatedInteger $Request.originSessionId) -or $Request.originSessionId -le 0 -or
        !(Test-IsolatedInteger $Request.targetSessionId) -or $Request.targetSessionId -le 0 -or
        $Request.targetUserSid -isnot [string] -or !(Test-IsolatedSessionSid $Request.targetUserSid) -or
        $Request.targetAccount -isnot [string] -or [string]::IsNullOrWhiteSpace($Request.targetAccount) -or
        $Request.allowCurrent -isnot [bool]) { throw 'Invalid request version, mode or desktop binding.' }
    if ($Request.mode -eq 'run' -and (
        $Request.project -isnot [string] -or $Request.suite -isnot [string] -or
        $Request.snapshot -isnot [string] -or [string]::IsNullOrWhiteSpace($Request.snapshot))) {
        throw 'Missing project, suite or snapshot binding.'
    }
    if ($Identity.Elevated -or $Identity.Session -ne $Request.targetSessionId -or
        $Identity.UserSid -ne $Request.targetUserSid -or $Identity.Account -ne $Request.targetAccount) {
        throw 'The execution token, account or session differs from the requested limited interactive identity.'
    }
    if ($Request.allowCurrent -and ($Request.originSessionId -ne $Request.targetSessionId -or
        $Request.targetUserSid -ne $SubmitterSid)) { throw 'The current-session option requires the same submitting and executing RDP identity.' }
}

function Assert-RdpLiveDesktop {
    param($Request, [string]$JobId, $Identity, [string]$SubmitterSid)
    Assert-RdpBinding $Request $JobId $Identity $SubmitterSid
    $rows = @(Get-IsolatedTestSessions)
    $live = Select-IsolatedTestSession -Sessions $rows -OriginSessionId $Request.originSessionId -ConsoleSessionId (Get-IsolatedConsoleSessionId) -SessionId $Request.targetSessionId -User $Request.targetUserSid -AllowCurrent:$Request.allowCurrent
    if ($live.Account -ne $Request.targetAccount) { throw 'The live RDP account differs from the request.' }
    $name = Get-RdpInputDesktop
    if ($name -ine 'Default') { throw "Input desktop is '$name'. Unlock the target RDP desktop." }
    return $live
}

function Get-RdpInputDesktop {
    Initialize-IsolatedTestSessionApi
    [RdpTest.TestSessionApi]::InputDesktop()
}
