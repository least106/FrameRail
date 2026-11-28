#requires -Version 5.1
# Capture the pixels delivered by the target desktop, including occluding windows.
$ErrorActionPreference = 'Stop'
$jobId = [guid]::Empty
$session = [Diagnostics.Process]::GetCurrentProcess().SessionId
if (-not [guid]::TryParse($env:RDP_TEST_JOB_ID, [ref]$jobId) -or $jobId -eq [guid]::Empty -or
    $env:RDP_TEST_SESSION_ID -ne [string]$session -or
    -not $env:RDP_TEST_OUTPUT -or -not [IO.Directory]::Exists($env:RDP_TEST_OUTPUT)) {
    throw 'Run the desktop probe through the RDP test worker in its bound session.'
}
. (Join-Path $PSScriptRoot '..\Session.ps1')
$actualSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$match = @(Get-IsolatedTestSessions | Where-Object {
    $_.Id -eq $session -and $_.State -eq 0 -and $_.Protocol -eq 2 -and $_.UserSid -eq $actualSid -and -not $_.Error
})
if ($session -eq 0 -or $session -eq (Get-IsolatedConsoleSessionId) -or $match.Count -ne 1) {
    throw 'The bound user does not have an active independent RDP desktop.'
}
Add-Type -AssemblyName System.Windows.Forms, System.Drawing

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Runtime.InteropServices;
public static class RdpProbeHit {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("imm32.dll")] public static extern bool ImmDisableIME(uint threadId);
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(Point pt);
}
'@

$null = [RdpProbeHit]::SetProcessDPIAware()
# This probe draws markers and checks a button. A text service started by its
# window could otherwise keep the probe's private job alive after the capture.
$null = [RdpProbeHit]::ImmDisableIME([uint32]::MaxValue)
$result = [ordered]@{ jobId = $jobId.ToString('N'); session = $session; passed = $false;
    markerA = $null; markerB = $null; hit = $false; error = $null }
$form = [Windows.Forms.Form]::new()
$capture = $null
try {
    $form.Text = 'RDP desktop probe'
    $form.ImeMode = 'Disable'
    $form.StartPosition = 'CenterScreen'
    $form.FormBorderStyle = 'FixedToolWindow'
    $form.ClientSize = [Drawing.Size]::new(240, 125)
    $form.AutoScaleMode = 'None'
    $form.TopMost = $true
    $form.ShowInTaskbar = $false
    $left = [Windows.Forms.Panel]::new()
    $left.SetBounds(20, 12, 100, 48)
    $left.BackColor = [Drawing.Color]::Fuchsia
    $right = [Windows.Forms.Panel]::new()
    $right.SetBounds(120, 12, 100, 48)
    $right.BackColor = [Drawing.Color]::Lime
    $button = [Windows.Forms.Button]::new()
    $button.SetBounds(65, 77, 110, 30)
    $button.Text = 'Hit target'
    $form.Controls.AddRange(@($left, $right, $button))
    $form.Show()
    $form.Activate()
    $form.Refresh()
    $watch = [Diagnostics.Stopwatch]::StartNew()
    do {
        [Windows.Forms.Application]::DoEvents()
        if ($null -ne $capture) { $capture.Dispose() }
        $capture = [Drawing.Bitmap]::new($form.ClientSize.Width, $form.ClientSize.Height)
        $graphics = [Drawing.Graphics]::FromImage($capture)
        try { $graphics.CopyFromScreen($form.PointToScreen([Drawing.Point]::Empty), [Drawing.Point]::Empty, $form.ClientSize) }
        finally { $graphics.Dispose() }
        $a = $capture.GetPixel(70, 36)
        $b = $capture.GetPixel(170, 36)
        $point = $button.PointToScreen([Drawing.Point]::new(55, 15))
        $result.markerA = $a.Name
        $result.markerB = $b.Name
        $result.hit = [RdpProbeHit]::WindowFromPoint($point) -eq $button.Handle
        $result.passed = $result.hit -and $a.R -ge 235 -and $a.G -le 20 -and $a.B -ge 235 -and
            $b.R -le 20 -and $b.G -ge 235 -and $b.B -le 20
        if ($result.passed) { break }
        Start-Sleep -Milliseconds 60
    } while ($watch.Elapsed.TotalSeconds -lt 5)
    if (-not $result.passed) { throw 'Screen capture or button hit-test did not match the probe. Check the unlocked RDP desktop.' }
} catch {
    $result.error = $_.Exception.Message
} finally {
    try {
        if ($capture) { $capture.Save((Join-Path $env:RDP_TEST_OUTPUT 'probe.png'), [Drawing.Imaging.ImageFormat]::Png) }
    } catch { $result.passed = $false; $result.error = "Screenshot: $($_.Exception.Message)" }
    if ($capture) { $capture.Dispose() }
    $form.Dispose()
    $result | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $env:RDP_TEST_OUTPUT 'probe.json')
}
if (-not $result.passed) { [Console]::Error.WriteLine($result.error); exit 1 }
exit 0
