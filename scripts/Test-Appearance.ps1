param([string]$BuildDirectory='.deps/build/prototype',[string]$OutputDirectory='.deps/prototype/appearance-matrix')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskOutputDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$OutputDirectory))
$taskOldScale = $env:QT_SCALE_FACTOR
$taskOldOutput = $env:LOCALCUT_APPEARANCE_DIR
$taskOldBaseline = $env:LOCALCUT_APPEARANCE_BASELINE
# Native tests use repository-relative fixtures and outputs.
Push-Location -LiteralPath $ProjectRoot
try {
    $env:LOCALCUT_APPEARANCE_BASELINE = $null
    foreach ($taskStyle in @('windows11','windowsvista','Windows','Fusion')) {
        foreach ($taskScale in @('1','1.5','2')) {
            $env:QT_SCALE_FACTOR = $taskScale
            $env:LOCALCUT_APPEARANCE_DIR = Join-Path $taskOutputDir "$taskStyle-$taskScale"
            New-Item -ItemType Directory -Path $env:LOCALCUT_APPEARANCE_DIR -Force | Out-Null
            & "$taskBuildDir\appearance-tests.exe" -style $taskStyle -o "$env:LOCALCUT_APPEARANCE_DIR\test.txt,txt"
            if ($LASTEXITCODE -ne 0) { Get-Content "$env:LOCALCUT_APPEARANCE_DIR\test.txt"; throw "Appearance failed: $taskStyle / $taskScale" }
            Write-Host "PASS: $taskStyle / scale $taskScale"
        }
    }
} finally {
    $env:QT_SCALE_FACTOR = $taskOldScale
    $env:LOCALCUT_APPEARANCE_DIR = $taskOldOutput
    $env:LOCALCUT_APPEARANCE_BASELINE = $taskOldBaseline
    Pop-Location
}
