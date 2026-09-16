param([switch]$Analyze,[string]$BuildDirectory='.deps/build/prototype')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
# Combine first: Windows PowerShell 5.1 lacks GetFullPath(path, basePath).
$taskBuildDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskArgs = @('-S', "$ProjectRoot\app", '-B', $taskBuildDir, '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$MltPrefix;$DepsPrefix",
    "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake", '-DVCPKG_MANIFEST_MODE=OFF',
    "-DVCPKG_INSTALLED_DIR=$DepsRoot\installed", "-DVCPKG_TARGET_TRIPLET=$DepsTriplet", "-DVCPKG_HOST_TRIPLET=$DepsTriplet",
    "-DVCPKG_OVERLAY_TRIPLETS=$ProjectRoot\dependencies\triplets", "-DLOCALCUT_ANALYZE=$($Analyze.IsPresent.ToString().ToUpperInvariant())")
& $CMakeExe @taskArgs
if ($LASTEXITCODE -ne 0) { throw 'Prototype configure failed.' }
& $CMakeExe --build $taskBuildDir
if ($LASTEXITCODE -ne 0) { throw 'Prototype build failed.' }
