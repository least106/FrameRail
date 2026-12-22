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
function Confirm-DropdownReport([string]$JobId) {
    $qt = Read-Report 'output\controls.json'
    $controls = 'previewQuality','sourceAudio','insertPlacement','audioTarget','rangeScope','targetTrack','effectChoice','monitorColorMode','exportFormat','exportCodec','exportQuality'
    $states = 'closed','hover','focus','open','disabled'
    if ($qt.jobId -cne $JobId -or $qt.arrows.Count -ne $controls.Count * $states.Count) {
        throw "Expected this job to report all $($controls.Count * $states.Count) dropdown observations."
    }
    foreach ($control in $controls) {
        foreach ($state in $states) {
            $matches = @($qt.arrows | Where-Object { $_.control -ceq $control -and $_.state -ceq $state })
            if ($matches.Count -ne 1) { throw "Expected exactly one observation of $control/$state." }
            $sample = $matches[0]
            foreach ($flag in 'enabled','hovered','focused','popupVisible') {
                if ($sample.$flag -isnot [bool]) { throw "Missing boolean observation $flag for $control/$state." }
            }
            $ratio = $sample.arrowContrastRatio
            if ($ratio -isnot [decimal] -and $ratio -isnot [double] -and $ratio -isnot [int] -and $ratio -isnot [long]) {
                throw "Missing numeric arrow contrast for $control/$state."
            }
            if ($sample.enabled -ne ($state -cne 'disabled') -or $sample.popupVisible -ne ($state -ceq 'open') -or
                ($state -cne 'open' -and ($sample.hovered -ne ($state -ceq 'hover') -or $sample.focused -ne ($state -ceq 'focus'))) -or
                !($ratio -gt 0.10 -and $ratio -le 1.0)) {
                throw "Unexpected dropdown state or arrow contrast for $control/$state."
            }
        }
    }
    Assert-Image 'output\controls.png' { param($image) $image.Width -eq 1500 -and $image.Height -eq ($controls.Count * 90 + 130) }
    Assert-Image 'output\controls-window.png' { param($image) $image.Width -gt 100 -and $image.Height -gt 100 }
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
$dropdowns = $result.project -ceq 'framerai' -and $result.suite -ceq 'dropdowns'
if ($expectedFailure) {
    if ($result.state -ne 'testFailed' -or $result.exitCode -ne 1 -or $result.processExitCode -ne 1) {
        throw 'Expected the deliberate failure to be reported by both the suite and the worker.'
    }
} elseif ((!$dropdowns -and $result.suite -cne 'smoke') -or $result.state -ne 'passed' -or $result.exitCode -ne 0 -or $result.processExitCode -ne 0) {
    throw 'Expected a successful suite.'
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
    $log = Get-Content -Encoding UTF8 -Raw -LiteralPath (Join-Path $job.FullName 'output\qtest.txt')
    if ($dropdowns) {
        if ($log -notmatch 'PASS\s+:\s+AppearanceTests::dropdownsAndTools\(\)') { throw 'Expected dropdownsAndTools to pass.' }
        Confirm-DropdownReport $result.id
        'qtest.txt', 'controls.json', 'controls.png', 'controls-window.png'
    } else {
        $qt = Read-Report 'output\report.json'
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
    }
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
