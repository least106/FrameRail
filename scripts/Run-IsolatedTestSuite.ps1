param([Parameter(Mandatory=$true)][string]$TestRoot,[switch]$Full)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$null=Assert-IsolatedTestSession
. "$PSScriptRoot\IsolatedSuiteSnapshot.ps1"
$taskRoot=[IO.Path]::GetFullPath($TestRoot)
$taskId=$env:FRAMERAI_TEST_JOB_ID
$taskMode=if ($Full) { 'Full' } else { 'Smoke' }
$request=Get-Content -LiteralPath $env:FRAMERAI_TEST_CONTEXT -Raw -Encoding UTF8 | ConvertFrom-Json
if ($taskId -notmatch '^[a-f0-9]{32}$' -or $request.mode -cne $taskMode) { throw 'Suite request mismatch.' }
$bound=$null -ne $request.PSObject.Properties['suiteHash']
$taskLog=Join-Path $taskRoot ".deps\logs\$taskId"
$work=Join-Path $taskLog 'work'
$fixtures=Join-Path $work '.deps\prototype'
$null=New-Item -ItemType Directory -Path $taskLog
$null=New-Item -ItemType Directory -Path $fixtures
Write-Host "Logs: $taskLog"
$env:SDL_AUDIODRIVER='dummy'
$env:LOCALCUT_APPEARANCE_BASELINE=$null
$env:LOCALCUT_APPEARANCE_DIR=Join-Path $taskLog 'appearance'
$env:LOCALCUT_STILL_DIR=Join-Path $work '.deps\still-images'
if ($bound) {
    $snapshot=Read-IsolatedSuiteSnapshot $taskRoot $taskId $taskMode $request.suiteHash
    $taskBin=Join-Path $taskRoot ".deps\build\$taskId"
    Write-Host "Bound suite: $($request.suiteHash)"
} else {
    Write-Host 'Legacy deployment: no build snapshot requested. Results only describe the installed executables.'
    $taskBin=Join-Path $taskRoot '.deps\build\session'
    $null=Assert-IsolatedTestSession
    & "$taskRoot\scripts\New-PrototypeFixtures.ps1"
}
# Only named media inputs cross job boundaries. MediaTests regenerates the JSON projects here.
foreach ($name in Get-IsolatedSuiteSamples $Full) {
    Copy-Item -LiteralPath "$taskRoot\.deps\prototype\$name" -Destination $fixtures
    if ($bound) { Assert-IsolatedFile "$fixtures\$name" $snapshot.samples.$name }
}
. "$taskRoot\scripts\Enter-Dev.ps1"
Set-Location -LiteralPath $work
$taskResults=@()
foreach ($test in Get-IsolatedSuiteTests $Full $bound) {
    $null=Assert-IsolatedTestSession
    $exe="$test.exe"
    $binary=Join-Path $taskBin $exe
    $hash=Get-IsolatedFileHash $binary
    if ($bound) {
        if ($hash -ne $snapshot.programs.$exe) { throw "Changed binary: $exe" }
        if ($Full) { Assert-IsolatedFile "$taskBin\verify-export.exe" $snapshot.programs.'verify-export.exe' }
    }
    Write-Host "Running $test"
    $global:LASTEXITCODE=$null
    $ErrorActionPreference='Continue'
    if ($test -eq 'media-tests') {
        & $binary $fixtures *> "$taskLog\$test.txt"
    } else {
        & $binary -o "$taskLog\$test.txt,txt" *> "$taskLog\$test-console.txt"
    }
    $code=$global:LASTEXITCODE
    $ErrorActionPreference='Stop'
    if ($null -eq $code) { throw "$test did not return an exit code" }
    $taskResults+=[pscustomobject]@{test=$test;exitCode=$code;binarySha256=$hash;job=$taskId;suiteHash=$request.suiteHash}
    $taskResults | ConvertTo-Json | Set-Content -LiteralPath "$taskLog\results.json" -Encoding UTF8
    if ($test -eq 'media-tests') {
        if ($code -ne 0) { throw "Fixture/media test failed. See $taskLog" }
        if (!(Test-Path -LiteralPath "$fixtures\test-project.json") -or
            ($Full -and !(Test-Path -LiteralPath "$fixtures\real-project.json"))) {
            throw 'Media test did not generate the required projects for this job.'
        }
    }
}
if ($bound) { $null=Read-IsolatedSuiteSnapshot $taskRoot $taskId $taskMode $request.suiteHash }
$taskResults | Format-Table test,exitCode
if ($taskResults | Where-Object exitCode -ne 0) { throw "Some tests failed. See $taskLog" }
