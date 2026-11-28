#requires -Version 5.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Destination)
$ErrorActionPreference = 'Stop'
$destinationPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
# Create a new snapshot each time. A registered snapshot can still be running.
$null = New-Item -ItemType Directory -Path $destinationPath
$bin = [IO.Directory]::CreateDirectory((Join-Path $destinationPath 'bin')).FullName
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Install the Visual C++ Build Tools and a Windows SDK to build the desktop sample.' }
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
}
$program = Join-Path $bin 'window-test.exe'
$object = Join-Path $bin 'WindowTest.obj'
$source = Join-Path $PSScriptRoot 'WindowTest.cpp'
& cl.exe /nologo /utf-8 /W4 /WX /EHsc /std:c++17 /O2 /MT /DUNICODE /D_UNICODE "/Fo$object" "/Fe$program" $source /link /INCREMENTAL:NO user32.lib gdi32.lib gdiplus.lib wtsapi32.lib | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Desktop sample compilation failed ($LASTEXITCODE)." }
[IO.File]::Delete($object)
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'desktop-tests.json') -Destination $destinationPath
Write-Output (Join-Path $destinationPath 'desktop-tests.json')
