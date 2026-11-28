#requires -Version 5.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$JobDirectory, [switch]$ExplicitCurrent)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$job = Get-Item -LiteralPath $JobDirectory
function Read-Report([string]$File) {
    Get-Content -LiteralPath (Join-Path $job.FullName $File) -Encoding UTF8 -Raw | ConvertFrom-Json
}
function Assert-Image([string]$File, [scriptblock]$Check) {
    $image = [Drawing.Bitmap]::new((Join-Path $job.FullName $File))
    try {
        if ($image.RawFormat.Guid -ne [Drawing.Imaging.ImageFormat]::Png.Guid -or !(& $Check $image)) {
            throw "PNG evidence differs from the expected desktop state: $File"
        }
    } finally { $image.Dispose() }
}
$result = Read-Report 'result.json'
if ($result.id -cne $job.Name -or $result.mode -ne 'run' -or $result.snapshot -notmatch '^[0-9a-f]{64}$' -or
    $result.inputDesktop -ne 'Default' -or $result.session -lt 1 -or $result.protocol -ne 2 -or !$result.userSid) {
    throw 'Job identity, snapshot or separate execution desktop is missing or inconsistent.'
}
if ($ExplicitCurrent) {
    if ($result.project -cne 'desktop-sample' -or $result.suite -cne 'smoke' -or $result.session -ne $result.originSessionId) {
        throw 'Expected an explicitly local RDP run of the desktop sample.'
    }
} elseif ($result.session -eq $result.originSessionId) { throw 'Expected execution in a separate RDP session.' }
$expectedFailure = $result.project -ceq 'desktop-sample' -and $result.suite -ceq 'failure-evidence'
if ($expectedFailure) {
    if ($result.state -ne 'testFailed' -or $result.exitCode -ne 1 -or $result.processExitCode -ne 1) {
        throw 'Expected the deliberate failure to be reported by both the suite and the worker.'
    }
} elseif ($result.suite -cne 'smoke' -or $result.state -ne 'passed' -or $result.exitCode -ne 0 -or $result.processExitCode -ne 0) {
    throw 'Expected a successful smoke suite.'
}
$required = if ($result.project -ceq 'desktop-sample') {
    $click = Read-Report 'output\result.json'
    if ($click.jobId -cne $result.id -or $click.session -ne $result.session -or $click.clicks -ne 1 -or
        !$click.buttonHit -or !$click.screenshotSaved -or $click.passed -eq $expectedFailure) {
        throw 'Sample report does not confirm the expected click, screenshot and exit status.'
    }
    if ($expectedFailure -and $click.error -ne 'Deliberate failing assertion after the observed click') {
        throw 'The sample failed for an unexpected reason.'
    }
    Assert-Image 'output\window.png' {
        param($image)
        $pixel = $image.GetPixel(40,40)
        $pixel.G -ge 235 -and $pixel.R -le 20 -and $pixel.B -le 20
    }
    'window.png', 'result.json'
} elseif ($result.project -ceq 'framerai') {
    $probe = Read-Report 'probe\probe.json'
    if ($result.probeExitCode -ne 0 -or !$probe.passed -or !$probe.hit -or $probe.jobId -cne $result.id -or
        $probe.session -ne $result.session) { throw 'The drawing/hit-test probe did not confirm this job.' }
    Assert-Image 'probe\probe.png' {
        param($image)
        $a = $image.GetPixel(70,36)
        $b = $image.GetPixel(170,36)
        $a.R -ge 235 -and $a.G -le 20 -and $a.B -ge 235 -and $b.R -le 20 -and $b.G -ge 235 -and $b.B -le 20
    }
    $qt = Read-Report 'output\report.json'
    $log = Get-Content -Encoding UTF8 -Raw -LiteralPath (Join-Path $job.FullName 'output\qtest.txt')
    if ($log -notmatch 'PASS\s+:\s+AppearanceTests::checkboxPixels\(\)') { throw 'Expected the named Qt test to pass.' }
    if ($qt.states.Count -ne 8 -or @($qt.states | Where-Object { !$_.visible -or $_.contrastPixelRatio -le 0.08 }).Count -gt 0) {
        throw 'Incomplete Qt report or an indicator failed its visible-contrast threshold.'
    }
    foreach ($name in 'off','off-hover','pressed','on','on-hover','disabled-on','disabled-off','focus') {
        $state = @($qt.states | Where-Object state -ceq $name)
        if ($state.Count -ne 1 -or $state[0].checked -ne ($name -in 'on','on-hover','disabled-on')) {
            throw "Missing or unexpected checkbox state: $name"
        }
    }
    Assert-Image 'output\checkbox-states.png' {
        param($image)
        if ($image.Width -ne 1600 -or $image.Height -ne 160) { return $false }
        # AppearanceTests draws 48x48 indicator crops 175 pixels apart. Compare off and on.
        for ($y = 65; $y -lt 113; $y++) {
            for ($x = 180; $x -lt 228; $x++) {
                if ($image.GetPixel($x,$y).ToArgb() -ne $image.GetPixel(($x + 3 * 175),$y).ToArgb()) { return $true }
            }
        }
        return $false
    }
    Assert-Image 'output\editor.png' { param($image) $image.Width -gt 100 -and $image.Height -gt 100 }
    'qtest.txt', 'report.json', 'checkbox-states.png', 'editor.png'
} else { throw "Unexpected reference project: $($result.project)" }
foreach ($name in $required) {
    $artifact = @($result.artifacts | Where-Object path -ceq $name)
    $bytes = (Get-Item -LiteralPath (Join-Path $job.FullName "output\$name")).Length
    if ($artifact.Count -ne 1 -or !$artifact[0].present -or $artifact[0].bytes -ne $bytes -or $bytes -le 0) {
        throw "Worker artifact inventory does not match: $name"
    }
}
[pscustomobject]@{ id=$result.id; project=$result.project; suite=$result.suite; snapshot=$result.snapshot
    origin=$result.originSessionId; session=$result.session; state=$result.state; verifiedArtifacts=$required } | ConvertTo-Json
