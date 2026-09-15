param([switch]$SkipBuild,[switch]$Ui,[switch]$Export,[switch]$Real)
$ErrorActionPreference = 'Stop'
if (-not $SkipBuild) { & "$PSScriptRoot\Build-Prototype.ps1" }
. "$PSScriptRoot\Enter-Dev.ps1"
& "$PSScriptRoot\New-PrototypeFixtures.ps1"
$taskDir = "$DepsRoot\prototype"
New-Item -ItemType Directory -Path $taskDir -Force | Out-Null
& "$DepsRoot\build\prototype\model-tests.exe" -o "$taskDir\model-tests.txt,txt"
$taskCode = $LASTEXITCODE
Get-Content -LiteralPath "$taskDir\model-tests.txt"
if ($taskCode -ne 0) { throw "Model tests failed: $taskCode" }
& "$DepsRoot\build\prototype\media-tests.exe" $taskDir
if ($LASTEXITCODE -ne 0) { throw 'Media tests failed.' }
& "$DepsRoot\build\prototype\export-tests.exe" -o "$taskDir\export-tests.txt,txt"
$taskCode = $LASTEXITCODE
Get-Content -LiteralPath "$taskDir\export-tests.txt"
if ($taskCode -ne 0) { throw 'Export lifecycle tests failed.' }
if ($Ui) {
    & "$DepsRoot\build\prototype\editor-tests.exe" -o "$taskDir\editor-tests.txt,txt"
    $taskCode = $LASTEXITCODE
    Get-Content -LiteralPath "$taskDir\editor-tests.txt"
    if ($taskCode -ne 0) { throw 'Editor regression tests failed.' }
    & "$DepsRoot\build\prototype\timeline-tests.exe" -o "$taskDir\timeline-tests.txt,txt"
    $taskCode = $LASTEXITCODE
    Get-Content -LiteralPath "$taskDir\timeline-tests.txt"
    if ($taskCode -ne 0) { throw 'Timeline interaction tests failed.' }
    $taskUiModes = @([pscustomobject]@{ Mode='--ui-test'; Prefix='' })
    if ($Real) { $taskUiModes += [pscustomobject]@{ Mode='--ui-real'; Prefix='real-' } }
    foreach ($taskMode in $taskUiModes) {
        & "$DepsRoot\build\prototype\localcut.exe" $taskMode.Mode $taskDir 2> "$taskDir\$($taskMode.Prefix)ui.log"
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
        & "$DepsRoot\build\prototype\localcut.exe" --render "$taskDir\$ProjectName" $taskOutput $Begin $End $Codec --worker > "$taskDir\$Key-progress.txt" 2> "$taskDir\$Key.log"
        $taskClock.Stop()
        if ($LASTEXITCODE -ne 0) { Get-Content "$taskDir\$Key.log" -Tail 35; throw 'Export tests failed.' }
        $taskMeasurements.Add([ordered]@{ key=$Key; codec=$Codec; start=$Begin; end=$End; frames=($End-$Begin); secondsIncludingValidation=$taskClock.Elapsed.TotalSeconds; bytes=(Get-Item -LiteralPath $taskOutput).Length; output=(Split-Path -Leaf $taskOutput) })
        & "$DepsRoot\build\prototype\verify-export.exe" "$taskDir\$ProjectName" $taskOutput $Begin $End "$taskDir\compare-$Key.json" 2> "$taskDir\compare-$Key.log"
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
