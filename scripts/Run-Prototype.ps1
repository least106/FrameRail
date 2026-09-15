param([string]$Project)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$taskApp = "$DepsRoot\build\prototype\localcut.exe"
if (-not (Test-Path -LiteralPath $taskApp)) { throw 'Run scripts/Build-Prototype.ps1 first.' }
if ($Project) { & $taskApp $Project } else { & $taskApp }
if ($LASTEXITCODE -ne 0) { throw "LocalCut exited with code $LASTEXITCODE" }
