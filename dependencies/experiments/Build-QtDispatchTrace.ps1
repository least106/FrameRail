# Opt-in, isolated Qt 6.11.1 Windows Qt6Core.dll for mixed-timeline-check.
# Use the exact vcpkg release build cached for this checkout. No installation.
param([string]$OutputDirectory='.deps/splice-loop-20261212')
$ErrorActionPreference='Stop'
. "$PSScriptRoot/../../scripts/Enter-Dev.ps1"
$build=Join-Path $DepsRoot 'installed/vcpkg/blds/qtbase/x64-windows-release-rel'
$cache=Get-Content -LiteralPath "$build/CMakeCache.txt" -Encoding UTF8
$source=($cache -match '^CMAKE_HOME_DIRECTORY:INTERNAL=')[0].Split('=',2)[1]
$compiler=($cache -match '^CMAKE_CXX_COMPILER:FILEPATH=')[0].Split('=',2)[1]
$windows=Join-Path $source 'src/corelib/kernel'
$stock=Get-FileHash -LiteralPath "$build/bin/Qt6Core.dll"
if($stock.Hash -ne (Get-FileHash -LiteralPath "$DepsPrefix/bin/Qt6Core.dll").Hash){
    throw 'The cached Qt core DLL does not match the installed one.'
}
$target=[IO.Path]::GetFullPath((Join-Path $ProjectRoot $OutputDirectory))
if(!$target.StartsWith("$DepsRoot\",[StringComparison]::OrdinalIgnoreCase) -or $target.StartsWith("$DepsRoot\installed\",[StringComparison]::OrdinalIgnoreCase)){
    throw 'Use a separate experiment directory under .deps.'
}
[void][IO.Directory]::CreateDirectory($target)
$utf8=[Text.UTF8Encoding]::new($false)

# Keep the callback local to the test executable. Only message numbers and
# timings cross the interface. Preserve GetLastError even around Windows APIs.
$timing=@'
#include <chrono>
namespace {
struct FrameRaiSpan {
    int kind;
    unsigned message = 0;
    static long long now() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    long long start = now();
    ~FrameRaiSpan() noexcept {
        const DWORD error = GetLastError();
        const auto end = now();
        using Callback = void (*)(int, unsigned, long long, long long);
        static const auto callback = reinterpret_cast<Callback>(
            GetProcAddress(GetModuleHandleW(nullptr), "framerai_qt_span"));
        if (callback) callback(kind, message, start, end);
        SetLastError(error);
    }
};
}
'@

function Add-SpanText([string]$where,[string]$insert) {
    if($where -eq '' -or $script:code.IndexOf($where) -lt 0 -or $script:code.IndexOf($where) -ne $script:code.LastIndexOf($where)){
        throw "Qt source changed at $where"
    }
    $script:code=$script:code.Replace($where,$insert)
}

$unit='qeventdispatcher_win'
$code=[IO.File]::ReadAllText("$windows/$unit.cpp").Replace("`r`n","`n")
Add-SpanText 'QT_BEGIN_NAMESPACE' "$timing`nQT_BEGIN_NAMESPACE"
Add-SpanText '    sendPostedEvents();' '    { FrameRaiSpan delivery{10}; sendPostedEvents(); }'
Add-SpanText 'PeekMessage(&msg, 0, 0, 0, PM_REMOVE)' '([&] { FrameRaiSpan peek{7}; return PeekMessage(&msg, 0, 0, 0, PM_REMOVE); }())'
Add-SpanText 'DispatchMessage(&msg);' '{ FrameRaiSpan dispatched{8, msg.message}; DispatchMessage(&msg); }'
# Both the zero-time poll and the normal, interruptible idle wait stay intact.
foreach($call in @('MsgWaitForMultipleObjectsEx(0, NULL, 0, QS_ALLINPUT, MWMO_ALERTABLE)',
                   'MsgWaitForMultipleObjectsEx(0, NULL, INFINITE, QS_ALLINPUT, MWMO_ALERTABLE | MWMO_INPUTAVAILABLE)')){
    Add-SpanText $call "([&] { FrameRaiSpan wait{9}; return $call; }())"
}
[IO.File]::WriteAllText("$target/$unit.cpp",$code,$utf8)
$rules=Get-Content -LiteralPath "$build/build.ninja" -Encoding UTF8
$rule=$rules -match '^build .*Core\.dir\\kernel\\qeventdispatcher_win\.cpp\.obj: CXX_COMPILER'
if($rule.Count -ne 1){throw 'Missing Qt dispatcher build edge'}
$index=[array]::IndexOf($rules,$rule[0])
$flags=$rules[($index+1)..($index+5)] -match '^  (DEFINES|FLAGS|INCLUDES) = ' -replace '^  \w+ = ',''
if($flags.Count -ne 3 -or $flags[2] -notmatch 'QtCore[\\/]6\.11\.1'){throw 'Expected Qt 6.11.1 compile flags'}
# Use the original forced include, avoiding machine-specific mapped PCH files.
$flags[1]=$flags[1] -replace ' /(Yu|Fp)\S+',''
$flags[2]+=' -I"'+$windows+'"'
$edge=$rules -match '^build .*: CXX_SHARED_LIBRARY_LINKER__Core_Release '
if($edge.Count -ne 1){throw 'Missing Qt Core library link edge'}
$i=[array]::IndexOf($rules,$edge[0])
$opts=$rules[($i+1)..($i+7)]
$linkFlags=($opts -match '^  LINK_FLAGS = ') -replace '^  LINK_FLAGS = ',''
$libs=($opts -match '^  LINK_LIBRARIES = ') -replace '^  LINK_LIBRARIES = ',''
$objects=($edge[0].Split('|')[0] -replace '^build .+?Release ','') -split '\s+' | Where-Object {$_}
$replaced=0
$paths=foreach($file in $objects+($libs -split '\s+')) {
    if(!$file){continue}
    $name=[IO.Path]::GetFileName($file)
    if("$unit.cpp" -eq ($name -replace '\.obj$','')){
        $name -replace '\.cpp\.obj$','.obj'
        ++$replaced
    }elseif([IO.Path]::IsPathRooted($file)){
        '"'+(Resolve-Path -LiteralPath $file).Path+'"'
    }elseif($file.Contains('\')){
        '"'+(Resolve-Path -LiteralPath "$build/$file").Path+'"'
    }else{
        $file
    }
}
if($replaced -ne 1 -or !$libs -or !$linkFlags){throw 'Missing core link inputs'}
[IO.File]::WriteAllLines("$target/core-compile.rsp",[string[]]$flags,$utf8)
[IO.File]::WriteAllLines("$target/core-link.rsp",[string[]]($paths+$linkFlags),$utf8)
Push-Location -LiteralPath $target
try {
    & $compiler '@core-compile.rsp' /c "$unit.cpp"
    if($LASTEXITCODE){throw 'Qt observer compilation failed'}
    & "$(Split-Path $compiler)/link.exe" '@core-link.rsp' /dll /manifest:embed /version:6.11 /out:Qt6Core.dll /pdb:Qt6Core.pdb /implib:Qt6Core.lib
    if($LASTEXITCODE){throw 'Qt observer link failed'}
    Get-FileHash -LiteralPath 'Qt6Core.dll'
} finally {
    Pop-Location
}
