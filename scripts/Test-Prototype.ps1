param([switch]$SkipBuild,[switch]$Ui,[switch]$Export,[switch]$Real,[string]$BuildDirectory='.deps/build/prototype')
$ErrorActionPreference = 'Stop'
if (-not $SkipBuild) { & "$PSScriptRoot\Build-Prototype.ps1" -BuildDirectory $BuildDirectory }
. "$PSScriptRoot\Enter-Dev.ps1"
# Native tests use repository-relative fixtures and outputs.
Push-Location -LiteralPath $ProjectRoot
try {
$taskBuildDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
& "$PSScriptRoot\New-PrototypeFixtures.ps1"
$taskDir = "$DepsRoot\prototype"
New-Item -ItemType Directory -Path $taskDir -Force | Out-Null
& "$taskBuildDir\range-layout-tests.exe" -o "$taskDir\range-layout-tests.txt,txt"
if ($LASTEXITCODE -ne 0) { throw "Range layout tests failed." }
& "$taskBuildDir\model-tests.exe" -o "$taskDir\model-tests.txt,txt"
$taskCode = $LASTEXITCODE
Get-Content -LiteralPath "$taskDir\model-tests.txt"
if ($taskCode -ne 0) { throw "Model tests failed: $taskCode" }
& "$taskBuildDir\media-tests.exe" $taskDir
if ($LASTEXITCODE -ne 0) { throw 'Media tests failed.' }
& "$taskBuildDir\export-tests.exe" -o "$taskDir\export-tests.txt,txt"
$taskCode = $LASTEXITCODE
Get-Content -LiteralPath "$taskDir\export-tests.txt"
if ($taskCode -ne 0) { throw 'Export lifecycle tests failed.' }
if ($Ui) {
    & "$taskBuildDir\appearance-tests.exe" -o "$taskDir\appearance-tests.txt,txt"
    $taskCode = $LASTEXITCODE
    Get-Content -LiteralPath "$taskDir\appearance-tests.txt"
    if ($taskCode -ne 0) { throw 'Control appearance tests failed.' }
    & "$taskBuildDir\editor-tests.exe" -o "$taskDir\editor-tests.txt,txt"
    $taskCode = $LASTEXITCODE
    Get-Content -LiteralPath "$taskDir\editor-tests.txt"
    if ($taskCode -ne 0) { throw 'Editor regression tests failed.' }
    foreach ($taskCheck in @('range-display-tests','range-editor-tests','capture-tests')) {
        & "$taskBuildDir\$taskCheck.exe" -o "$taskDir\$taskCheck.txt,txt"
        $taskCode = $LASTEXITCODE
        Get-Content -LiteralPath "$taskDir\$taskCheck.txt"
        if ($taskCode -ne 0) { throw "$taskCheck failed." }
    }
    & "$taskBuildDir\timeline-tests.exe" -o "$taskDir\timeline-tests.txt,txt"
    $taskCode = $LASTEXITCODE
    Get-Content -LiteralPath "$taskDir\timeline-tests.txt"
    if ($taskCode -ne 0) { throw 'Timeline interaction tests failed.' }
    $taskUiModes = @([pscustomobject]@{ Mode='--ui-test'; Prefix='' })
    if ($Real) { $taskUiModes += [pscustomobject]@{ Mode='--ui-real'; Prefix='real-' } }
    foreach ($taskMode in $taskUiModes) {
        & "$taskBuildDir\localcut.exe" $taskMode.Mode $taskDir 2> "$taskDir\$($taskMode.Prefix)ui.log"
        if ($LASTEXITCODE -ne 0) { throw 'UI tests failed.' }
        $taskUiResult = Get-Content -Raw -LiteralPath "$taskDir\$($taskMode.Prefix)ui-result.json" | ConvertFrom-Json
        if (-not $taskUiResult.passed -or (Test-Path -LiteralPath (Join-Path $taskDir $taskUiResult.cancelledOutput))) {
            throw 'Closing the editor did not cancel its export correctly.'
        }
        $taskUiResult | ConvertTo-Json
    }
}
if ($Export) {
    $taskMeasurements = [System.Collections.Generic.List[object]]::new()
    function Test-Render([string]$ProjectName,[int]$Begin,[int]$End,[string]$Codec,[string]$Key) {
        $taskOutput = "$taskDir\$Key-$([guid]::NewGuid().ToString('N')).mkv"
        $taskClock = [Diagnostics.Stopwatch]::StartNew()
        & "$taskBuildDir\localcut.exe" --render "$taskDir\$ProjectName" $taskOutput $Begin $End $Codec --worker > "$taskDir\$Key-progress.txt" 2> "$taskDir\$Key.log"
        $taskClock.Stop()
        if ($LASTEXITCODE -ne 0) { Get-Content "$taskDir\$Key.log" -Tail 35; throw 'Export tests failed.' }
        $taskMeasurements.Add([ordered]@{ key=$Key; codec=$Codec; start=$Begin; end=$End; frames=($End-$Begin); secondsIncludingValidation=$taskClock.Elapsed.TotalSeconds; bytes=(Get-Item -LiteralPath $taskOutput).Length; output=(Split-Path -Leaf $taskOutput) })
        & "$taskBuildDir\verify-export.exe" "$taskDir\$ProjectName" $taskOutput $Begin $End "$taskDir\compare-$Key.json" 2> "$taskDir\compare-$Key.log"
        if ($LASTEXITCODE -ne 0) { Get-Content "$taskDir\compare-$Key.log" -Tail 20; throw 'Preview/export comparison failed.' }
    }
    foreach ($taskCodec in @('libx264','av1_nvenc')) {
        Test-Render 'test-project.json' 0 240 $taskCodec "synthetic-$taskCodec"
    }
    Test-Render 'test-project.json' 90 150 'libx264' 'synthetic-range'
    if ($Real) {
        $taskProject = Get-Content -Raw "$taskDir\real-project.json" | ConvertFrom-Json
        $taskEnd = ($taskProject.clips | ForEach-Object { $_.start + $_.duration } | Measure-Object -Maximum).Maximum
        foreach ($taskCodec in @('libx264','av1_nvenc')) { Test-Render 'real-project.json' 0 $taskEnd $taskCodec "real-$taskCodec" }
    }
    $taskMeasurements | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$taskDir\export-measurements.json" -Encoding utf8
}

} finally { Pop-Location }
