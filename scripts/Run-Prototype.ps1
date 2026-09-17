param([string]$Project,[string]$BuildDirectory='.deps/build/prototype')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$taskApp = Join-Path ([IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))) 'localcut.exe'
if (-not (Test-Path -LiteralPath $taskApp)) { throw 'Run scripts/Build-Prototype.ps1 first.' }
# Relative project paths and default outputs belong to this checkout, even
# when invoked from CLion or a terminal with another working directory.
$taskProject = if ($Project) { [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$Project)) } else { $null }
Push-Location -LiteralPath $ProjectRoot
try {
    if ($taskProject) { & $taskApp $taskProject } else { & $taskApp }
    if ($LASTEXITCODE -ne 0) { throw "LocalCut exited with code $LASTEXITCODE" }
} finally { Pop-Location }
