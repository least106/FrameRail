param([string]$Project,[string]$BuildDirectory='.deps/build/prototype')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$taskApp = Join-Path ([IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))) 'localcut.exe'
if (-not (Test-Path -LiteralPath $taskApp)) { throw 'Run scripts/Build-Prototype.ps1 first.' }
if ($Project) { & $taskApp $Project } else { & $taskApp }
if ($LASTEXITCODE -ne 0) { throw "LocalCut exited with code $LASTEXITCODE" }
