param([string]$BuildDirectory='.deps/matroska-block-experiment',[switch]$ModuleOnly,[switch]$Preview)
$ErrorActionPreference='Stop'
$experiment=$PSScriptRoot
. (Join-Path $experiment '../../../scripts/Enter-Dev.ps1')
$build=[IO.Path]::GetFullPath((Join-Path $ProjectRoot $BuildDirectory))
$ffBuild=Join-Path $DepsRoot 'installed/vcpkg/blds/ffmpeg'
$ffRelease=Join-Path $ffBuild ($DepsTriplet+'-rel')
$shared=(Resolve-Path (Join-Path $experiment '../../matroska-pcm')).Path
$sourceEntry=Select-String -LiteralPath (Join-Path $ffRelease 'ffbuild/config.mak') -Pattern '^SRC_PATH=(.+)$'
if(!$sourceEntry){throw 'Missing configured FFmpeg source directory'}
$sourceName=Split-Path $sourceEntry.Matches[0].Groups[1].Value.Trim() -Leaf
$src=Join-Path (Join-Path $ffBuild 'src') $sourceName
if((Get-Content (Join-Path $src 'RELEASE') -Raw).Trim() -ne '9.0.1'){throw 'Need FFmpeg 9.0.1'}
$format=Join-Path $ffRelease 'libavformat'
if((Get-FileHash (Join-Path $format 'avformat-63.dll')).Hash -ne (Get-FileHash (Join-Path $DepsPrefix 'bin/avformat-63.dll')).Hash){throw 'FFmpeg object build and installed DLL must match'}
$stage=Join-Path $build 'source/libavformat'
$bin=Join-Path $build 'bin'
New-Item -ItemType Directory -Force -Path $stage,$bin | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
foreach($name in @('framerai_block.h','framerai_cluster.inc')){Copy-Item -LiteralPath (Join-Path $shared $name) -Destination $stage -Force}
$file=Join-Path $stage 'matroskadec.c'
[IO.File]::WriteAllText($file,[IO.File]::ReadAllText((Join-Path $src 'libavformat/matroskadec.c')).Replace("`r`n","`n"),$utf8)
if(![IO.File]::ReadAllText($file).Contains('#include "framerai_cluster.inc"')){
 Push-Location -LiteralPath $ProjectRoot
 try {
  $stageRoot=(Resolve-Path (Join-Path $build 'source') -Relative).Replace('\','/') -replace '^\./',''
  $patch=Join-Path $shared 'ffmpeg-9.0.1-block-headers.patch'
  & git apply --no-index --check --directory=$stageRoot $patch
  if($LASTEXITCODE){throw 'Matroska patch check failed'}
  & git apply --no-index --directory=$stageRoot $patch
  if($LASTEXITCODE){throw 'Matroska patch failed'}
 } finally { Pop-Location }
}
$object=Join-Path $build 'matroskadec.obj'
& cl.exe /nologo /c /std:c17 /MD /O2 /utf-8 /DHAVE_AV_CONFIG_H /DX264_API_IMPORTS /DHAVE_UNISTD_H=0 /D_ISOC11_SOURCE /D_FILE_OFFSET_BITS=64 /D_LARGEFILE_SOURCE /DWIN32_LEAN_AND_MEAN /D_USE_MATH_DEFINES /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_WARNINGS /D_WIN32_WINNT=0x0600 /DPIC /DZLIB_CONST /DWIN32 /D_WINDOWS /DNDEBUG "/I$ffRelease" "/I$src" "/I$src/libavformat" "/I$src/compat/atomics/win32" "/I$src/compat/stdbit" "/I$shared" "/I$DepsPrefix/include" "/Fo$object" $file
if($LASTEXITCODE){throw 'Matroska test demuxer failed to compile'}
$def=Join-Path $build 'avformat.def'
$exports=Get-Content -LiteralPath (Join-Path $format 'avformat-63.def') | Where-Object {$_ -notmatch '^\s*av_framerai_matroska_(next_header|cluster)\s*$'}
$exports+=@('    av_framerai_matroska_next_header')
if($Preview){$exports+='    av_framerai_matroska_cluster'}
[IO.File]::WriteAllLines($def,[string[]]$exports,$utf8)
$objects=@(Get-ChildItem -File -LiteralPath $format -Filter '*.o' | Where-Object Name -ne 'matroskadec.o' | ForEach-Object {'"'+$_.FullName+'"'})
$objects+='"'+$object+'"'
$rsp=Join-Path $build 'avformat-objects.rsp'
[IO.File]::WriteAllLines($rsp,[string[]]$objects,$utf8)
$import=Join-Path $build 'avformat.lib'
& link.exe /nologo /DLL /MACHINE:X64 /INCREMENTAL:NO /OPT:REF /OPT:ICF "/DEF:$def" "/IMPLIB:$import" "/OUT:$bin/avformat-63.dll" "@$rsp" "/LIBPATH:$DepsPrefix/lib" avcodec.lib swresample.lib avutil.lib z.lib secur32.lib ncrypt.lib crypt32.lib ws2_32.lib dav1d.lib libx264.lib mfuuid.lib ole32.lib strmiids.lib user32.lib dl.lib bcrypt.lib
if($LASTEXITCODE){throw 'Matroska test DLL failed to link'}
if(-not $ModuleOnly){
 & cl.exe /nologo /std:c++20 /Zc:__cplusplus /EHsc /MD /O2 /utf-8 /W4 /permissive- /DNOMINMAX "/I$shared" "/I$DepsPrefix/include" "/I$DepsPrefix/include/Qt6" "/I$DepsPrefix/include/Qt6/QtCore" "/Fo$build/benchmark.obj" "/Fe$bin/matroska-pcm-index.exe" (Join-Path $experiment 'Benchmark.cpp') /link "/LIBPATH:$DepsPrefix/lib" $import avutil.lib avcodec.lib swresample.lib Qt6Core.lib
 if($LASTEXITCODE){throw 'Experiment benchmark failed to compile'}
}
Write-Output $bin
