#requires -Version 5.1
[CmdletBinding()]
param([ValidateRange(1,600)][int]$Seconds = 30, [string]$ReadyFile)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class SourceDesktopSample {
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] struct LastInput { public uint Size, Tick; }
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("kernel32.dll")] static extern bool ProcessIdToSessionId(uint pid, out uint sid);
    [DllImport("user32.dll", SetLastError=true)] static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll", SetLastError=true)] static extern bool GetLastInputInfo(ref LastInput input);
    public static Point Cursor() {
        Point p; if (!GetCursorPos(out p)) throw new Win32Exception(); return p;
    }
    public static uint InputTick() {
        LastInput i = new LastInput(); i.Size = (uint)Marshal.SizeOf(typeof(LastInput));
        if (!GetLastInputInfo(ref i)) throw new Win32Exception(); return i.Tick;
    }
    public static int ForegroundSession(IntPtr hwnd) {
        uint pid, session;
        return hwnd != IntPtr.Zero && GetWindowThreadProcessId(hwnd, out pid) != 0 && ProcessIdToSessionId(pid, out session)
            ? (int)session : -1;
    }
}
'@
# Compare neighboring samples in memory. Do not retain key values, window titles,
# screenshots or coordinates. The last-input timestamp also changes on mouse input.
$clock = [Diagnostics.Stopwatch]::StartNew()
$summary = [ordered]@{ originSessionId = [Diagnostics.Process]::GetCurrentProcess().SessionId
    started = [DateTime]::UtcNow.ToString('o'); finished = $null; intervalMilliseconds = 100
    samples = 0; foregroundChanges = 0; foregroundUnavailable = 0; foregroundInOtherSession = 0
    cursorChanges = 0; inputTimestampChanges = 0 }
while ($clock.Elapsed.TotalSeconds -lt $Seconds) {
    $window = [SourceDesktopSample]::GetForegroundWindow()
    $session = [SourceDesktopSample]::ForegroundSession($window)
    $cursor = [SourceDesktopSample]::Cursor()
    $tick = [SourceDesktopSample]::InputTick()
    if ($session -lt 0) { $summary.foregroundUnavailable++ }
    elseif ($session -ne $summary.originSessionId) { $summary.foregroundInOtherSession++ }
    if ($summary.samples -gt 0) {
        if ($window -ne $previousWindow) { $summary.foregroundChanges++ }
        if ($cursor.X -ne $previousCursor.X -or $cursor.Y -ne $previousCursor.Y) { $summary.cursorChanges++ }
        if ($tick -ne $previousTick) { $summary.inputTimestampChanges++ }
    }
    $summary.samples++
    if ($summary.samples -eq 1 -and $ReadyFile) {
        $stream = [IO.File]::Open($ReadyFile, 'CreateNew', 'Write', 'Read')
        $stream.Dispose()
    }
    $previousWindow = $window
    $previousCursor = $cursor
    $previousTick = $tick
    Start-Sleep -Milliseconds 100
}
$summary.finished = [DateTime]::UtcNow.ToString('o')
$summary | ConvertTo-Json
