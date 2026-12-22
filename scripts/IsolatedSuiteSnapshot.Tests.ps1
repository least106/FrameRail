# Offline checks for Windows PowerShell 5.1 and PowerShell 7. All inputs are text fixtures.
$ErrorActionPreference='Stop'
. "$PSScriptRoot\IsolatedSuiteSnapshot.ps1"
$checkout=Split-Path $PSScriptRoot -Parent
$id=[guid]::NewGuid().ToString('N')
$root="$checkout\.deps\suite-checks\$id"
$logs="$root\.deps\logs\$id"
$bin="$root\.deps\build\$id"
$fixtures="$logs\work\.deps\prototype"
$manifest="$root\.jobs\$id\suite.json"
$results="$logs\results.json"
function New-Fixture([string]$Path) {
    $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    [IO.File]::WriteAllText($Path,'test data')
    Get-IsolatedFileHash $Path
}
function Assert-Rejected([string]$Reason,[scriptblock]$Action,[string]$Expected) {
    try { & $Action | Out-Null } catch {
        if ($_.Exception.Message -notlike "$Expected*") { throw }
        Write-Output "PASS $Reason"
        return
    }
    throw "Unexpected acceptance: $Reason"
}
$tests=@(Get-IsolatedSuiteTests $true $true)
$registered=[regex]::Matches((Get-Content "$checkout\app\CMakeLists.txt" -Raw),'add_test\(NAME ([-a-z]+)') |
    ForEach-Object { $_.Groups[1].Value }
if (Compare-Object $registered $tests) { throw 'Bound Full must run every CTest target exactly once.' }
if ((Get-IsolatedSuiteTests $false $true) -join ',' -ne 'media-tests,model-tests,range-display-tests') {
    throw 'Unexpected Smoke tests.'
}
$files=@{}
$runtime=@{}
$samples=@{}
foreach ($test in ($tests+'verify-export')) { $files["$test.exe"]=New-Fixture "$bin\$test.exe" }
foreach ($file in Get-IsolatedSuiteRuntime) { $runtime[$file]=New-Fixture "$root\$file" }
foreach ($file in Get-IsolatedSuiteSamples $true) { $samples[$file]=New-Fixture "$fixtures\$file" }
$null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($manifest))
@{job=$id;mode='Full';programs=$files;runtime=$runtime;samples=$samples} |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifest -Encoding UTF8
$hash=Get-IsolatedFileHash $manifest
$rows=foreach ($test in $tests) {
    [pscustomobject]@{job=$id;test=$test;binarySha256=$files["$test.exe"];suiteHash=$hash;exitCode=0}
}
function Test-Results { Assert-IsolatedSuiteResults $root $id 'Full' $hash }
function Write-Results($Records) { $Records | ConvertTo-Json | Set-Content -LiteralPath $results -Encoding UTF8 }
Write-Results $rows
Test-Results
Write-Output "PASS complete suite ($($tests.Count) tests)"
Assert-Rejected 'wrong mode' { Read-IsolatedSuiteSnapshot $root $id 'Smoke' $hash } 'Wrong suite manifest'
Assert-Rejected 'wrong manifest hash' { Read-IsolatedSuiteSnapshot $root $id 'Full' ('0'*64) } 'Suite manifest changed'
foreach ($file in @("$bin\editor-tests.exe","$bin\verify-export.exe","$root\.deps\mlt\lib\mlt\mltsdl2.dll","$fixtures\real-a.mkv")) {
    [IO.File]::AppendAllText($file,'changed')
    Assert-Rejected "changed $([IO.Path]::GetFileName($file))" { Test-Results } 'Suite input changed'
    $null=New-Fixture $file
}
Write-Results $rows[1..($rows.Count-1)]
Assert-Rejected 'missing result' { Test-Results } 'Incomplete suite'
Write-Results ($rows[1,0]+$rows[2..($rows.Count-1)])
Assert-Rejected 'wrong order' { Test-Results } 'Unverified result'
foreach ($key in 'job','binarySha256','suiteHash','exitCode') {
    $original=$rows[0].$key
    $rows[0].$key=if ($key -eq 'exitCode') { 1 } else { 'stale' }
    Write-Results $rows
    Assert-Rejected "wrong $key" { Test-Results } 'Unverified result'
    $rows[0].$key=$original
}
Write-Results $rows
Test-Results

$mixed="$root\.deps\mixed-timeline.json"
$copy="$root\snapshot.json"
@{snapshot=$root;git='example'} | ConvertTo-Json | Set-Content -LiteralPath $mixed -Encoding UTF8
Copy-Item -LiteralPath $mixed -Destination $copy
function Test-Mixed { & "$PSScriptRoot\Test-MixedTimeline.ps1" -TestRoot $root -CheckManifest }
if ((Test-Mixed) -ne (Get-IsolatedFileHash $mixed)) { throw 'Incorrect mixed manifest hash.' }
Write-Output 'PASS matching mixed manifest'
foreach ($file in $mixed,$copy) {
    [IO.File]::AppendAllText($file,' ')
    Assert-Rejected "changed $([IO.Path]::GetFileName($file))" { Test-Mixed } 'Active mixed timeline configuration'
    Copy-Item -LiteralPath $mixed -Destination $copy -Force
}
