param([switch]$Analyze,[string]$BuildDirectory='.deps/build/prototype')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
# Combine first: Windows PowerShell 5.1 lacks GetFullPath(path, basePath).
$taskBuildDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
# CMake caches absolute paths. A project move or a Build Tools upgrade
# can remove them even though the current developer shell is usable.
$taskFreshArgs = @()
$taskCache = Join-Path $taskBuildDir 'CMakeCache.txt'
if (Test-Path -LiteralPath $taskCache) {
    $taskCacheText = Get-Content -LiteralPath $taskCache -Raw -Encoding UTF8
    $taskCachedBuild = [regex]::Match($taskCacheText,'(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=([^\r\n]+)').Groups[1].Value
    $taskCachedSource = [regex]::Match($taskCacheText,'(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=([^\r\n]+)').Groups[1].Value
    $taskSourceDir = [IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,'app'))
    if ($taskCachedBuild.Replace('\','/').TrimEnd('/') -ine $taskBuildDir.Replace('\','/').TrimEnd('/') -or
        $taskCachedSource.Replace('\','/').TrimEnd('/') -ine $taskSourceDir.Replace('\','/').TrimEnd('/')) {
        Write-Host 'Project/build directory moved; regenerating CMake configuration.'
        $taskFreshArgs = @('--fresh')
    } else {
        $taskToolPattern = '(?m)^CMAKE_(?:C_COMPILER|CXX_COMPILER|LINKER|MT|RC_COMPILER|MAKE_PROGRAM):FILEPATH=([^\r\n]+)'
        foreach ($taskMatch in [regex]::Matches($taskCacheText,$taskToolPattern)) {
            $taskCachedTool = $taskMatch.Groups[1].Value
            if ([IO.Path]::IsPathRooted($taskCachedTool) -and
                -not (Test-Path -LiteralPath $taskCachedTool -PathType Leaf)) {
                Write-Host "Cached build tool is missing ($taskCachedTool). Regenerating CMake configuration."
                $taskFreshArgs = @('--fresh')
                break
            }
        }
    }
}
& "$PSScriptRoot\Set-RelocatableMlt.ps1" -Prefix $MltPrefix
$taskArgs = $taskFreshArgs + @('-S', "$ProjectRoot\app", '-B', $taskBuildDir, '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$MltPrefix;$DepsPrefix",
    "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake", '-DVCPKG_MANIFEST_MODE=OFF',
    "-DVCPKG_INSTALLED_DIR=$DepsRoot\installed", "-DVCPKG_TARGET_TRIPLET=$DepsTriplet", "-DVCPKG_HOST_TRIPLET=$DepsTriplet",
    "-DVCPKG_OVERLAY_TRIPLETS=$ProjectRoot\dependencies\triplets", "-DLOCALCUT_ANALYZE=$($Analyze.IsPresent.ToString().ToUpperInvariant())")
& $CMakeExe @taskArgs
if ($LASTEXITCODE -ne 0) { throw 'Prototype configure failed.' }
& $CMakeExe --build $taskBuildDir
if ($LASTEXITCODE -ne 0) { throw 'Prototype build failed.' }
