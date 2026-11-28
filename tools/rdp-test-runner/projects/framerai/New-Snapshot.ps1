#requires -Version 5.1
[CmdletBinding()]
param([Parameter(Mandatory)][string]$DeployedRoot,
      [Parameter(Mandatory)][string]$Destination)
$ErrorActionPreference = 'Stop'
$deployed = (Get-Item -LiteralPath $DeployedRoot).FullName
$destinationPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
$build = Join-Path $deployed '.deps\build\session'
$prefix = Join-Path $deployed '.deps\installed\x64-windows-release'
$mlt = Join-Path $deployed '.deps\mlt'
$program = Get-Item -LiteralPath (Join-Path $build 'appearance-tests.exe')
$required = @("$prefix\Qt6\plugins\platforms\qwindows.dll", "$prefix\Qt6\plugins\styles\qmodernwindowsstyle.dll",
    "$mlt\bin\mlt++-7.dll", "$mlt\lib\mlt\mltcore.dll", "$mlt\share\mlt\profiles")
foreach ($path in $required) { $null = Get-Item -LiteralPath $path }
$null = New-Item -ItemType Directory -Path $destinationPath
$bin = [IO.Directory]::CreateDirectory((Join-Path $destinationPath 'bin')).FullName
Copy-Item -LiteralPath $program.FullName -Destination $bin
# Reproduce DLL lookup order of the deployed test EXE: its adjacent DLLs win.
foreach ($source in @($build, "$mlt\bin", "$prefix\bin")) {
    foreach ($file in Get-ChildItem -LiteralPath $source -Filter '*.dll' -File) {
        $target = Join-Path $bin $file.Name
        if (-not [IO.File]::Exists($target)) { [IO.File]::Copy($file.FullName, $target) }
    }
}
$plugins = Join-Path $prefix 'Qt6\plugins'
foreach ($file in Get-ChildItem -LiteralPath $plugins -Recurse -Filter '*.dll' -File) {
    $relative = $file.FullName.Substring($plugins.Length + 1)
    $target = Join-Path $destinationPath "qt-plugins\$relative"
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Copy($file.FullName, $target)
}
$modules = [IO.Directory]::CreateDirectory((Join-Path $destinationPath 'mlt\lib\mlt')).FullName
Get-ChildItem -LiteralPath "$mlt\lib\mlt" -Filter '*.dll' -File | Copy-Item -Destination $modules
$data = [IO.Directory]::CreateDirectory((Join-Path $destinationPath 'mlt\share')).FullName
Copy-Item -LiteralPath "$mlt\share\mlt" -Recurse -Destination $data
$manifestPath = Join-Path $destinationPath 'desktop-tests.json'
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'desktop-tests.json') -Destination $manifestPath
Write-Output $manifestPath
