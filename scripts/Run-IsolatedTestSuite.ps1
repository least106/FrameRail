param([Parameter(Mandatory=$true)][string]$TestRoot,[switch]$Full)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Test-Session.ps1"
$null=Assert-IsolatedTestSession
$taskRoot=[IO.Path]::GetFullPath($TestRoot)
Set-Location -LiteralPath $taskRoot
# Test output only: retain PCM processing, discard speaker output.
$env:SDL_AUDIODRIVER='dummy'
$env:LOCALCUT_APPEARANCE_BASELINE=$null
$taskLog=Join-Path $taskRoot ('.deps\logs\'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $taskLog -Force | Out-Null
$env:LOCALCUT_APPEARANCE_DIR=Join-Path $taskLog 'appearance'
. "$taskRoot\scripts\Enter-Dev.ps1"
$null=Assert-IsolatedTestSession
& "$taskRoot\scripts\New-PrototypeFixtures.ps1"
$taskBin=Join-Path $taskRoot '.deps\build\session'
$taskResults=@()
$null=Assert-IsolatedTestSession
if(-not (Test-Path -LiteralPath "$taskBin\media-tests.exe" -PathType Leaf)){throw 'Missing media test executable'}
# Native calls update the global value in nested PowerShell 5.1 scripts.
$global:LASTEXITCODE=$null
$ErrorActionPreference='Continue'
& "$taskBin\media-tests.exe" "$taskRoot\.deps\prototype" *> "$taskLog\media-tests.txt"
$taskErrorCode=$global:LASTEXITCODE
$ErrorActionPreference='Stop'
if($null -eq $taskErrorCode){throw 'Media test did not return an exit code'}
$taskResults += [pscustomobject]@{test='media-tests';exitCode=$taskErrorCode}
if($taskErrorCode -ne 0){throw "Fixture/media test failed. See $taskLog"}
$taskTests=if($Full){@('range-layout-tests','model-tests','timeline-tests','export-tests','editor-tests','capture-tests','range-display-tests','range-editor-tests','appearance-tests')}else{@('model-tests','range-display-tests')}
foreach($taskTest in $taskTests){
    $null=Assert-IsolatedTestSession
    Write-Host "Running $taskTest"
    if(-not (Test-Path -LiteralPath "$taskBin\$taskTest.exe" -PathType Leaf)){throw "Missing test executable: $taskTest"}
    $global:LASTEXITCODE=$null
    $ErrorActionPreference='Continue'
    & "$taskBin\$taskTest.exe" -o "$taskLog\$taskTest.txt,txt" *> "$taskLog\$taskTest-console.txt"
    $taskErrorCode=$global:LASTEXITCODE
    $ErrorActionPreference='Stop'
    if($null -eq $taskErrorCode){throw "Test did not return an exit code: $taskTest"}
    $taskResults += [pscustomobject]@{test=$taskTest;exitCode=$taskErrorCode}
}
$taskResults | ConvertTo-Json | Set-Content -LiteralPath "$taskLog\results.json" -Encoding UTF8
$taskResults | Format-Table
Write-Host "Logs: $taskLog"
if($taskResults | Where-Object exitCode -ne 0){throw 'Some tests failed. Read the logs; do not treat this as a full pass.'}