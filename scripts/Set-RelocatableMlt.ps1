# Normalize only the two MLT install metadata files. No binaries or caches are removed.
param([string]$Prefix=(Join-Path (Split-Path $PSScriptRoot -Parent) '.deps\mlt'))
$ErrorActionPreference = 'Stop'
$taskVariables = [ordered]@{
    prefix = '${pcfiledir}/../..'
    exec_prefix = '${prefix}'
    libdir = '${prefix}/lib'
    includedir = '${prefix}/include'
    datadir = '${prefix}/share'
}
foreach ($taskName in @('mlt-framework-7.pc','mlt++-7.pc')) {
    $taskFile = Join-Path $Prefix "lib\pkgconfig\$taskName"
    if (-not (Test-Path -LiteralPath $taskFile)) { continue }
    $taskOriginal = [IO.File]::ReadAllText($taskFile)
    $taskText = $taskOriginal
    foreach ($taskKey in $taskVariables.Keys) {
        $taskPattern = '(?m)^' + [regex]::Escape($taskKey) + '=[^\r\n]*'
        if (-not [regex]::IsMatch($taskText,$taskPattern)) { throw "Missing $taskKey in $taskFile" }
        $taskReplacement = $taskKey + '=' + $taskVariables[$taskKey]
        # A delegate keeps literal ${...} pkg-config variables out of regex substitution.
        $taskText = [regex]::Replace($taskText,$taskPattern,[System.Text.RegularExpressions.MatchEvaluator]{param($match) $taskReplacement})
    }
    if ($taskText -cne $taskOriginal) {
        [IO.File]::WriteAllText($taskFile,$taskText,(New-Object System.Text.UTF8Encoding($false)))
        Write-Host "Made MLT pkg-config metadata relocatable: $taskName"
    }
}
