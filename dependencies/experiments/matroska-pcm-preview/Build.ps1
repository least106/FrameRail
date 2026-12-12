param([string]$BuildDirectory='.deps/pcm-preview-experiment')
$ErrorActionPreference='Stop'
$experiment=$PSScriptRoot
$shared=(Resolve-Path (Join-Path $experiment '../../matroska-pcm')).Path
. (Join-Path $experiment '../../../scripts/Enter-Dev.ps1')
$root=[IO.Path]::GetFullPath((Join-Path $ProjectRoot $BuildDirectory))
$src=Join-Path $root 'src'
if(Test-Path -LiteralPath $src){throw "Use a new build directory: $src"}
$ffRel=Join-Path $BuildDirectory 'ff'
& (Join-Path $experiment '../matroska-pcm-index/Build.ps1') -BuildDirectory $ffRel -ModuleOnly -Preview
New-Item -ItemType Directory -Path $src|Out-Null
Get-ChildItem -LiteralPath (Join-Path $DepsRoot 'sources/mlt') -Force | Where-Object Name -ne '.git' | Copy-Item -Destination $src -Recurse
Push-Location -LiteralPath $ProjectRoot
try{
 $relative=(Resolve-Path -LiteralPath $src -Relative).Replace('\','/') -replace '^\./',''
 $avSource=Join-Path $src 'src/modules/avformat/producer_avformat.c'
 $patches=@(Join-Path $experiment 'mlt-sdl-pull-observer.patch')
 if(![IO.File]::ReadAllText($avSource).Contains('#include "preview_pcm.h"')){
  $patches=@(Join-Path $shared 'mlt-header-preview.patch')+$patches
 }
 foreach($patch in $patches){
  & git apply --no-index --check --directory=$relative $patch
  if($LASTEXITCODE){throw "$patch does not match the configured MLT build sources"}
  & git apply --no-index --directory=$relative $patch
  if($LASTEXITCODE){throw "Cannot apply $patch"}
 }
}finally{Pop-Location}
$av=Join-Path $src 'src/modules/avformat'
Copy-Item (Join-Path $shared 'preview_pcm.h'),(Join-Path $shared 'framerai_block.h') -Destination $av
$build=Join-Path $root 'mlt-build'
$options=@('-G','Ninja','-DCMAKE_BUILD_TYPE=Release',"-DCMAKE_INSTALL_PREFIX=$root/private-install",
 "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake",'-DVCPKG_MANIFEST_MODE=OFF',
 "-DVCPKG_INSTALLED_DIR=$DepsRoot/installed","-DVCPKG_TARGET_TRIPLET=$DepsTriplet","-DVCPKG_HOST_TRIPLET=$DepsTriplet",
 "-DVCPKG_OVERLAY_TRIPLETS=$ProjectRoot/dependencies/triplets",'-DWINDOWS_DEPLOY=OFF','-DBUILD_TESTING=OFF',
 '-DBUILD_DOCS=OFF','-DCLANG_FORMAT=OFF','-DUSE_AVDEVICE=OFF','-DMOD_AVFORMAT=ON','-DMOD_SDL2=ON',
 '-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /utf-8','-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /utf-8')
foreach($module in @('DECKLINK','FREI0R','GDK','GLAXNIMATE_QT6','JACKRACK','MOVIT','NDI','OLDFILM','OPENCV','OPENFX','PLUSGPL','RNNOISE','RTAUDIO','RUBBERBAND','SDL1','SOX','SPATIALAUDIO','VIDSTAB','VORBIS','XINE')){
 $options+="-DMOD_$module=OFF"
}
& $CMakeExe -S $src -B $build @options
if($LASTEXITCODE){throw 'Cannot configure isolated MLT modules'}
& $CMakeExe --build $build --target mltavformat mltsdl2 --parallel 12
if($LASTEXITCODE){throw 'Cannot build isolated MLT modules'}
$avDll=Get-ChildItem -LiteralPath $build -Recurse -Filter mltavformat.dll -File
$sdlDll=Get-ChildItem -LiteralPath $build -Recurse -Filter mltsdl2.dll -File
if(@($avDll).Count -ne 1 -or @($sdlDll).Count -ne 1){throw 'Ambiguous MLT module output'}
foreach($arm in @('baseline','candidate')){
 $repo=New-Item -ItemType Directory -Path (Join-Path $root $arm)
 Get-ChildItem -LiteralPath "$MltPrefix/lib/mlt" -File | Copy-Item -Destination $repo
 Copy-Item -LiteralPath $sdlDll.FullName -Destination $repo -Force
 if($arm -eq 'candidate'){Copy-Item -LiteralPath $avDll.FullName -Destination $repo -Force}
}
