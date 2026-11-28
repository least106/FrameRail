param(
    [Parameter(Mandatory)][string]$Manifest,
    [Parameter(Mandatory)][string[]]$Submitter,
    [switch]$Replace
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Common.ps1"
$config = Get-RdpConfiguration
$path = (Get-Item -LiteralPath $Manifest -ErrorAction Stop).FullName
$source = [IO.Path]::GetDirectoryName($path)
$name = [IO.Path]::GetFileName($path)
$inputManifest = Read-RdpJson $path
Assert-RdpName $inputManifest.project
$recordPath = Join-Path $config.registryRoot ($inputManifest.project + '.json')
if ([IO.File]::Exists($recordPath) -ne $Replace.IsPresent) { throw 'Use -Replace only to replace an existing project registration.' }
$sids = @(foreach ($user in $Submitter) {
    $sid = Get-RdpSid $user
    if ($config.submitterSids -notcontains $sid) { throw "Submitter has no installation inbox: $sid" }
    $sid
})
if (-not $sids.Count) { throw 'Select at least one authorized submitter.' }
# Copy into a fresh directory. Preserve a list of the entries created by this registration
# so a failed validation can be rolled back without traversing or deleting foreign entries.
$snapshotParent = [IO.Path]::GetFullPath($config.snapshotRoot).TrimEnd('\')
$stageId = [guid]::NewGuid().ToString('N')
$stage = [IO.Path]::GetFullPath((Join-Path $snapshotParent $stageId))
if ($stage.StartsWith($source.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Prepare the project snapshot outside its installation.' }
if (-not [IO.Directory]::Exists($snapshotParent) -or
    ([IO.File]::GetAttributes($snapshotParent) -band [IO.FileAttributes]::ReparsePoint)) { throw 'Invalid installation snapshot directory.' }
$null = New-Item -ItemType Directory -Path $stage -ErrorAction Stop
$created = [Collections.Generic.List[string]]::new()
$created.Add($stage)
try {
    foreach ($entry in Get-RdpSnapshotFiles $source -IncludeDirectories) {
        $relative = $entry.TrimEnd('\')
        Assert-RdpRelativePath $relative
        $target = Join-Path $stage $relative
        if ($entry.EndsWith('\')) {
            $null = New-Item -ItemType Directory -Path $target -ErrorAction Stop
            $created.Add($target)
        } else {
            # Reserve exclusively before streaming so even a partial copy belongs to this request.
            $destination = [IO.File]::Open($target,'CreateNew','Write','None')
            $created.Add($target)
            try {
                $inputFile = [IO.File]::OpenRead((Join-Path $source $relative))
                try { $inputFile.CopyTo($destination) } finally { $inputFile.Dispose() }
            } finally { $destination.Dispose() }
        }
    }
    $manifestCopy = Read-RdpJson (Join-Path $stage $name)
    if ($manifestCopy.version -ne 1 -or $manifestCopy.project -cne $inputManifest.project -or
        $manifestCopy.suites -isnot [pscustomobject] -or -not @($manifestCopy.suites.PSObject.Properties).Count) { throw 'Invalid version 1 project manifest.' }
    $snapshot = Get-RdpSnapshotId $stage
    foreach ($suite in $manifestCopy.suites.PSObject.Properties) {
        Assert-RdpName $suite.Name
        $null = ConvertTo-RdpSuite -Definition $suite.Value -Root $stage -Snapshot $snapshot
    }
    $record = [ordered]@{project=$manifestCopy.project; snapshot=$snapshot; snapshotRoot=$stage; manifest=$name; submitterSids=$sids}
    Write-RdpJson -Path $recordPath -Value $record -Replace:$Replace
} catch {
    $failure = $_
    try {
        if ([IO.Path]::GetDirectoryName($stage) -ine $snapshotParent -or [IO.Path]::GetFileName($stage) -cne $stageId -or
            ([IO.File]::GetAttributes($snapshotParent) -band [IO.FileAttributes]::ReparsePoint)) { throw 'Snapshot parent changed.' }
        for ($i = $created.Count - 1; $i -ge 0; $i--) {
            $item = [IO.Path]::GetFullPath($created[$i])
            if ($item -ine $stage -and !$item.StartsWith($stage + '\',[StringComparison]::OrdinalIgnoreCase)) {
                throw "Unexpected path in rollback: $item"
            }
            $ancestor = $item
            while ($ancestor -ine $snapshotParent) {
                if ([IO.File]::GetAttributes($ancestor) -band [IO.FileAttributes]::ReparsePoint) {
                    throw "Reparse point in rollback path: $ancestor"
                }
                $ancestor = [IO.Path]::GetDirectoryName($ancestor)
            }
            if ([IO.Directory]::Exists($item)) { [IO.Directory]::Delete($item,$false) }
            else { [IO.File]::Delete($item) }
        }
    } catch {
        Write-Warning "Failed to clean the unpublished snapshot '$stage': $($_.Exception.Message)"
    }
    throw $failure
}
$record | ConvertTo-Json
