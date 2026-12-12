param(
 [Parameter(Mandatory)][string]$TestRoot,
 [Parameter(Mandatory)][string]$ContinuousFixtures,
 [Parameter(Mandatory)][string]$Sparse,
 [Parameter(Mandatory)][string]$SparseReference,
 [Parameter(Mandatory)][string]$ShortBlockGroup,
 [Parameter(Mandatory)][string]$FullBlockGroup,
 [Parameter(Mandatory)][string]$StockAvformat,
 [Parameter(Mandatory)][string]$SdlObserver,
 [string]$BuildDirectory='.deps/build/prototype'
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\Enter-Dev.ps1"
$test=(Resolve-Path -LiteralPath $TestRoot).Path
$build=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$id=[guid]::NewGuid().ToString('N')
$stage=(New-Item -ItemType Directory -Path (Join-Path $test ".deps/preview-pcm-snapshots/$id")).FullName
function Get-Sha([string]$path){(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash}
$files=@{}
function Copy-Bound([string]$source,[string]$target){
 $parent=Split-Path -Parent $target
 [void][IO.Directory]::CreateDirectory($parent)
 Copy-Item -LiteralPath $source -Destination $target
 $hash=Get-Sha $target
 if($hash -ne (Get-Sha $source)){throw "Snapshot copy mismatch: $target"}
 $files[$target]=$hash
}
foreach($n in @('localcut','matroska-preview-benchmark','source-pcm-tests','source-preview-tests','capture-tests','export-tests','verify-export')){
 Copy-Bound "$build/$n.exe" "$stage/bin/$n.exe"
}
Copy-Bound "$build/matroska-preview-benchmark.exe" "$stage/stock/matroska-preview-benchmark.exe"
Copy-Bound $StockAvformat "$stage/stock/avformat-63.dll"
if((Get-Sha "$build/avformat-63.dll") -ne (Get-Sha "$DepsPrefix/bin/avformat-63.dll")){throw 'App-local FFmpeg does not match the installed package; rebuild the prototype'}
foreach($dll in Get-ChildItem -LiteralPath "$DepsPrefix/bin" -Filter '*.dll' -File){Copy-Bound $dll.FullName "$stage/runtime/$($dll.Name)"}
foreach($dll in Get-ChildItem -LiteralPath "$MltPrefix/bin" -Filter '*.dll' -File){Copy-Bound $dll.FullName "$stage/mlt/bin/$($dll.Name)"}
foreach($dll in Get-ChildItem -LiteralPath "$MltPrefix/lib/mlt" -Filter '*.dll' -File){
 Copy-Bound $dll.FullName "$stage/mlt/lib/mlt/$($dll.Name)"
 if($dll.Name -ne 'mltsdl2.dll'){Copy-Bound $dll.FullName "$stage/observed/$($dll.Name)"}
}
Copy-Bound $SdlObserver "$stage/observed/mltsdl2.dll"
foreach($n in @('ffmpeg','ffprobe')){Copy-Bound "$DepsPrefix/tools/ffmpeg/$n.exe" "$stage/ffmpeg/$n.exe"}
foreach($tree in @(@("$MltPrefix/share/mlt","$stage/mlt/share/mlt"),@("$DepsPrefix/Qt6/plugins","$stage/qt-plugins"))){
 $src=(Resolve-Path -LiteralPath $tree[0]).Path
 foreach($item in Get-ChildItem -LiteralPath $src -File -Recurse){
  $relative=$item.FullName.Substring($src.Length+1);Copy-Bound $item.FullName (Join-Path $tree[1] $relative)
 }
}
$continuous=(Resolve-Path -LiteralPath $ContinuousFixtures).Path
foreach($n in @('video-pcm.mkv','reference-44100.f32','reference-48000.f32','fixtures.json')){Copy-Bound (Join-Path $continuous $n) "$stage/material/continuous/$n"}
$sparseRefs=(Resolve-Path -LiteralPath $SparseReference).Path
foreach($n in @('reference-44100.f32','reference-48000.f32','reference.json')){Copy-Bound (Join-Path $sparseRefs $n) "$stage/material/sparse-ref/$n"}
Copy-Bound $Sparse "$stage/material/sparse.mkv"
Copy-Bound $ShortBlockGroup "$stage/material/blockgroup-short.mkv"
Copy-Bound $FullBlockGroup "$stage/material/blockgroup-full.mkv"
$cfg=[ordered]@{snapshot=$stage;continuous="$stage/material/continuous/video-pcm.mkv";continuousRefs="$stage/material/continuous";
 sparse="$stage/material/sparse.mkv";sparseRefs="$stage/material/sparse-ref";shortBlockGroup="$stage/material/blockgroup-short.mkv";fullBlockGroup="$stage/material/blockgroup-full.mkv";
 producer=(Get-Sha "$stage/mlt/lib/mlt/mltavformat.dll");sdl=(Get-Sha "$stage/mlt/lib/mlt/mltsdl2.dll");observer=(Get-Sha "$stage/observed/mltsdl2.dll");
 avformat=(Get-Sha "$stage/runtime/avformat-63.dll");stockAvformat=(Get-Sha "$stage/stock/avformat-63.dll");
 files=@($files.Keys|Sort-Object|ForEach-Object {@{path=$_;sha256=$files[$_]}})}
if($cfg.avformat -eq $cfg.stockAvformat -or $cfg.sdl -eq $cfg.observer){throw 'Missing independent FFmpeg or SDL control'}
$cfg|ConvertTo-Json -Depth 6|Set-Content -LiteralPath "$stage/snapshot.json" -Encoding UTF8
$config=Join-Path $test '.deps/preview-pcm-index.json'
$tmp="$config.$id.tmp"
Copy-Item -LiteralPath "$stage/snapshot.json" -Destination $tmp
Move-Item -LiteralPath $tmp -Destination $config -Force
Write-Output $stage
