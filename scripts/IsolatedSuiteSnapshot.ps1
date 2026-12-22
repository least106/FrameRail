# Common file lists for the interactive worker and the development checkout.
# Only fixed suites, runtime paths and sample names are accepted.
function Get-IsolatedSuiteTests([bool]$Full,[bool]$Bound) {
    'media-tests'
    if (-not $Full) { 'model-tests'; 'range-display-tests'; return }
    'range-layout-tests','model-tests','timeline-tests','export-tests','editor-tests',
        'capture-tests','range-display-tests','range-editor-tests','appearance-tests'
    if ($Bound) { 'container-tests','still-image-tests','still-editor-tests' }
}
function Get-IsolatedSuiteSamples([bool]$Full) {
    's1.mkv','s2.mkv','s3.wav','多音流 44k.mkv','silent-video.mkv'
    if ($Full) { 'real-a.mkv','real-b.mkv','real-audio.wav' }
}
function Get-IsolatedSuiteRuntime {
    'scripts\Run-IsolatedTestSuite.ps1','scripts\IsolatedSuiteSnapshot.ps1',
        'scripts\Test-Session.ps1','scripts\Enter-Dev.ps1','scripts\Run-IsolatedTestJob.ps1',
        '.deps\mlt\bin\mlt-7.dll','.deps\mlt\bin\mlt++-7.dll'
    foreach ($name in 'avformat','core','kdenlive','normalize','plus','qt6','resample','sdl2','xml') {
        ".deps\mlt\lib\mlt\mlt$name.dll"
    }
    $prefix='.deps\installed\x64-windows-release'
    foreach ($name in 'SDL2','Qt6Core','Qt6Gui','Qt6Test','Qt6Widgets','avcodec-63','avfilter-12','avformat-63','avutil-61','swresample-7','swscale-10') {
        "$prefix\bin\$name.dll"
    }
    "$prefix\Qt6\plugins\platforms\qwindows.dll"
    "$prefix\Qt6\plugins\imageformats\qjpeg.dll"
    "$prefix\tools\ffmpeg\ffmpeg.exe"
    "$prefix\tools\ffmpeg\ffprobe.exe"
}
function Get-IsolatedFileHash([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing suite input: $Path" }
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash
}
function Assert-IsolatedFile([string]$Path,[string]$Expected) {
    if ($Expected -notmatch '^[a-fA-F0-9]{64}$' -or (Get-IsolatedFileHash $Path) -ne $Expected) {
        throw "Suite input changed or not bound: $Path"
    }
}
function Get-IsolatedSourceHashes([string]$Root) {
    $hashes=[ordered]@{}
    $sources=@(Get-ChildItem -LiteralPath "$Root\app" -File)
    foreach ($dir in 'engine','media','model','tests','ui') {
        $sources+=Get-ChildItem -LiteralPath "$Root\app\$dir" -Recurse -File
    }
    foreach ($item in $sources) {
        $hashes[$item.FullName.Substring($Root.Length+1)]=Get-IsolatedFileHash $item.FullName
    }
    $hashes
}
function New-IsolatedSuiteSnapshot([string]$Root,[string]$BuildDirectory,[string]$JobId,[string]$Mode) {
    if ($Mode -notin 'Smoke','Full' -or $JobId -notmatch '^[a-f0-9]{32}$') { throw 'Invalid suite or job.' }
    $checkout=Split-Path $PSScriptRoot -Parent
    $build=[IO.Path]::GetFullPath([IO.Path]::Combine($checkout,$BuildDirectory))
    $cache=Get-Content -LiteralPath "$build\CMakeCache.txt" -Raw -Encoding UTF8
    $source=[regex]::Match($cache,'(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=([^\r\n]+)').Groups[1].Value
    if ($source.Replace('/','\') -ne "$checkout\app" -or $cache -notmatch '(?m)^CMAKE_BUILD_TYPE:STRING=Release\r?$') {
        throw 'Expected a configured Release build of this checkout. Run Build-Prototype.ps1 first.'
    }
    $full=$Mode -eq 'Full'
    $targets=@(Get-IsolatedSuiteTests $full $true)
    if ($full) { $targets+='verify-export' }
    $runtime=[ordered]@{}
    foreach ($file in Get-IsolatedSuiteRuntime) {
        $runtime[$file]=Get-IsolatedFileHash "$checkout\$file"
        Assert-IsolatedFile "$Root\$file" $runtime[$file]
    }
    $samples=[ordered]@{}
    foreach ($name in Get-IsolatedSuiteSamples $full) {
        $samples[$name]=Get-IsolatedFileHash "$Root\.deps\prototype\$name"
    }
    # Windows PowerShell may drop empty Git environment values when importing the VS shell.
    $revision=(& git -C $checkout rev-parse HEAD)
    if ($LASTEXITCODE -ne 0) { throw 'Unable to identify the source revision.' }
    $sources=Get-IsolatedSourceHashes $checkout
    . "$PSScriptRoot\Enter-Dev.ps1"
    & $CMakeExe --build $build --target @targets | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Failed to build the requested test programs.' }
    $bin=Join-Path $Root ".deps\build\$JobId"
    $null=New-Item -ItemType Directory -Path $bin
    $programs=[ordered]@{}
    foreach ($target in $targets) {
        $file="$target.exe"
        $programs[$file]=Get-IsolatedFileHash "$build\$file"
        Copy-Item -LiteralPath "$build\$file" -Destination $bin
        Assert-IsolatedFile "$bin\$file" $programs[$file]
    }
    foreach ($file in $sources.Keys) { Assert-IsolatedFile "$checkout\$file" $sources[$file] }
    $manifest="$Root\.jobs\$JobId\suite.json"
    [ordered]@{job=$JobId;mode=$Mode;revision=$revision;sourceFiles=$sources;programs=$programs;runtime=$runtime;samples=$samples} |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifest -Encoding UTF8
    Get-IsolatedFileHash $manifest
}
function Read-IsolatedSuiteSnapshot([string]$Root,[string]$JobId,[string]$Mode,[string]$Expected) {
    if ($Mode -notin 'Smoke','Full' -or $JobId -notmatch '^[a-f0-9]{32}$') { throw 'Invalid suite or job.' }
    $manifest="$Root\.jobs\$JobId\suite.json"
    $stream=[IO.File]::OpenRead($manifest)
    try {
        if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ne $Expected) { throw 'Suite manifest changed.' }
        $stream.Position=0
        $reader=New-Object IO.StreamReader($stream)
        try { $snapshot=$reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
    if ($snapshot.job -cne $JobId -or $snapshot.mode -cne $Mode) { throw 'Wrong suite manifest for this job.' }
    foreach ($file in Get-IsolatedSuiteRuntime) {
        Assert-IsolatedFile "$Root\$file" $snapshot.runtime.$file
    }
    $targets=@(Get-IsolatedSuiteTests ($Mode -eq 'Full') $true)
    if ($Mode -eq 'Full') { $targets+='verify-export' }
    foreach ($target in $targets) {
        $file="$target.exe"
        Assert-IsolatedFile "$Root\.deps\build\$JobId\$file" $snapshot.programs.$file
    }
    $snapshot
}
function Assert-IsolatedSuiteResults([string]$TaskRoot,[string]$TaskId,[string]$Mode,[string]$TaskSuiteHash) {
    $snapshot=Read-IsolatedSuiteSnapshot $TaskRoot $TaskId $Mode $TaskSuiteHash
    $logs="$TaskRoot\.deps\logs\$TaskId"
    foreach ($name in Get-IsolatedSuiteSamples ($Mode -eq 'Full')) {
        Assert-IsolatedFile "$logs\work\.deps\prototype\$name" $snapshot.samples.$name
    }
    # Avoid nesting the result array in Windows PowerShell 5.1.
    $records=Get-Content -LiteralPath "$logs\results.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    $expected=@(Get-IsolatedSuiteTests ($Mode -eq 'Full') $true)
    if ($records.Count -ne $expected.Count) { throw 'Incomplete suite results.' }
    for ($index=0;$index -lt $expected.Count;++$index) {
        $row=$records[$index]
        $exe=$expected[$index]+'.exe'
        $badExitCode=$row.exitCode -isnot [int] -and $row.exitCode -isnot [long]
        if ($row.job -cne $TaskId -or $row.suiteHash -ne $TaskSuiteHash -or $row.test -cne $expected[$index] -or
            $row.binarySha256 -ne $snapshot.programs.$exe -or $badExitCode -or $row.exitCode -ne 0) {
            throw "Unverified result for $exe"
        }
    }
}
