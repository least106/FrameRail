# Opt-in, isolated Qt 6.11.1 Windows platform plugin for mixed-timeline-check.
# Use the exact vcpkg release build cached for this checkout. No installation.
param([string]$OutputDirectory='.deps/splice-loop-20261212')
$ErrorActionPreference='Stop'
. "$PSScriptRoot/../../scripts/Enter-Dev.ps1"
$build=Join-Path $DepsRoot 'installed/vcpkg/blds/qtbase/x64-windows-release-rel'
$cache=Get-Content -LiteralPath "$build/CMakeCache.txt" -Encoding UTF8
$source=($cache -match '^CMAKE_HOME_DIRECTORY:INTERNAL=')[0].Split('=',2)[1]
$compiler=($cache -match '^CMAKE_CXX_COMPILER:FILEPATH=')[0].Split('=',2)[1]
$windows=Join-Path $source 'src/plugins/platforms/windows'
$stock=Get-FileHash -LiteralPath "$build/Qt6/plugins/platforms/qwindows.dll"
if($stock.Hash -ne (Get-FileHash -LiteralPath "$DepsPrefix/Qt6/plugins/platforms/qwindows.dll").Hash){
    throw 'The cached Qt platform plugin does not match the installed one.'
}
$target=[IO.Path]::GetFullPath((Join-Path $ProjectRoot $OutputDirectory))
if(!$target.StartsWith("$DepsRoot\",[StringComparison]::OrdinalIgnoreCase) -or $target.StartsWith("$DepsRoot\installed\",[StringComparison]::OrdinalIgnoreCase)){
    throw 'Use a separate experiment directory under .deps.'
}
[void][IO.Directory]::CreateDirectory($target)
$utf8=[Text.UTF8Encoding]::new($false)

# Keep the callback local to the test executable. Only message numbers and
# timings cross the interface. Preserve GetLastError even around failed GDI calls.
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

$units='qwindowscontext','qwindowstheme','qwindowsbackingstore'
$rules=Get-Content -LiteralPath "$build/build.ninja" -Encoding UTF8
$inputs=@()
foreach($unit in $units) {
    $code=[IO.File]::ReadAllText("$windows/$unit.cpp").Replace("`r`n","`n")
    Add-SpanText 'QT_BEGIN_NAMESPACE' "$timing`nQT_BEGIN_NAMESPACE"
    switch($unit) {
        'qwindowscontext' {
            $signature="LRESULT QT_WIN_CALLBACK qWindowsWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)`n{"
            Add-SpanText $signature "$signature`n    FrameRaiSpan dispatch{1, message};"
            $screen='return d->m_screenManager.handleScreenChanges();'
            Add-SpanText $screen "FrameRaiSpan screenChange{5};`n        $screen"
        }
        'qwindowstheme' {
            $signature="LRESULT QT_WIN_CALLBACK qThemeChangeObserverWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)`n{"
            Add-SpanText $signature "$signature`n    FrameRaiSpan dispatch{2, message};"
            $theme="void QWindowsTheme::handleThemeChange()`n{"
            Add-SpanText $theme "$theme`n    FrameRaiSpan themeChange{6};"
        }
        'qwindowsbackingstore' {
            $signature="void QWindowsBackingStore::flush(QWindow *window, const QRegion &region,`n                                 const QPoint &offset)`n{"
            Add-SpanText $signature "$signature`n    FrameRaiSpan flushSpan{3};"
            Add-SpanText 'if (!BitBlt(dc,' @'
const auto blit = [](auto... args) {
            FrameRaiSpan blitSpan{4};
            return BitBlt(args...);
        };
        if (!blit(dc,
'@
        }
    }
    [IO.File]::WriteAllText("$target/$unit.cpp",$code,$utf8)
    $rule=$rules -match "^build .*QWindowsIntegrationPlugin\.dir\\$unit\.cpp\.obj: CXX_COMPILER"
    if($rule.Count -ne 1){throw "Missing Qt build edge for $unit"}
    $index=[array]::IndexOf($rules,$rule[0])
    $options=$rules[($index+1)..($index+5)] -match '^  (DEFINES|FLAGS|INCLUDES) = ' -replace '^  \w+ = ',''
    if($options.Count -ne 3 -or $options[2] -notmatch 'QtCore[\\/]6\.11\.1'){throw 'Expected Qt 6.11.1 compile flags'}
    if(!$inputs.Count){$flags=$options}
    if(($options -join ' ') -ne ($flags -join ' ')){throw 'Unexpected per-source options'}
    $inputs+="$unit.cpp"
}

$edge=$rules -match '^build .*qwindows\.dll: CXX_MODULE_LIBRARY_LINKER__QWindowsIntegrationPlugin_Release '
if($edge.Count -ne 1){throw 'Missing Qt Windows module link edge'}
$i=[array]::IndexOf($rules,$edge[0])
$opts=$rules[($i+1)..($i+7)]
$linkFlags=($opts -match '^  LINK_FLAGS = ') -replace '^  LINK_FLAGS = ',''
$libs=($opts -match '^  LINK_LIBRARIES = ') -replace '^  LINK_LIBRARIES = ',''
$objects=($edge[0].Split('|')[0] -replace '^build .+?Release ','') -split '\s+' | Where-Object {$_}
$replaced=0
$paths=foreach($file in $objects+($libs -split '\s+')) {
    if(!$file){continue}
    $name=[IO.Path]::GetFileName($file)
    if($inputs -contains ($name -replace '\.obj$','')){
        $name -replace '\.cpp\.obj$','.obj'
        ++$replaced
    }elseif($file.Contains('\')){
        '"'+(Resolve-Path -LiteralPath "$build/$file").Path+'"'
    }else{
        $file
    }
}
if($replaced -ne $units.Count -or !$libs -or !$linkFlags){throw 'Missing platform link inputs'}
[IO.File]::WriteAllLines("$target/compile.rsp",[string[]]$flags,$utf8)
[IO.File]::WriteAllLines("$target/link.rsp",[string[]]($paths+$linkFlags),$utf8)
Push-Location -LiteralPath $target
try {
    & $compiler '@compile.rsp' /c @inputs
    if($LASTEXITCODE){throw 'Qt observer compilation failed'}
    & "$(Split-Path $compiler)/link.exe" '@link.rsp' /dll /manifest:embed /version:0.0 /out:qwindows.dll /pdb:qwindows.pdb /implib:qwindows.lib
    if($LASTEXITCODE){throw 'Qt observer link failed'}
    Get-FileHash -LiteralPath 'qwindows.dll'
} finally {
    Pop-Location
}
