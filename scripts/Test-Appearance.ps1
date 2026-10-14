param(
    [string]$BuildDirectory='.deps/build/session',
    [string]$OutputDirectory=('.deps/logs/appearance-'+(Get-Date -Format 'yyyyMMdd-HHmmss')),
    [switch]$Diagnostic,
    [switch]$Quick,
    [ValidateRange(10,600)][int]$ProcessTimeoutSeconds=120
)
$ErrorActionPreference='Stop'
# This script drives real windows and must never fall back to the working desktop.
. "$PSScriptRoot\Test-Session.ps1"
$taskSessionContext=Assert-IsolatedTestSession
$taskSession=$taskSessionContext.Id
. "$PSScriptRoot\Enter-Dev.ps1"
$taskBuildDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$BuildDirectory))
$taskOutputDir=[IO.Path]::GetFullPath([IO.Path]::Combine($ProjectRoot,$OutputDirectory))
$taskSaved=@{}
foreach($taskName in @('QT_SCALE_FACTOR','LOCALCUT_APPEARANCE_DIR','LOCALCUT_APPEARANCE_BASELINE','SDL_AUDIODRIVER')){
    $taskSaved[$taskName]=[Environment]::GetEnvironmentVariable($taskName,'Process')
}
function Invoke-AppearanceProcess([string]$Test,[string]$Directory,[string[]]$Arguments) {
    [void](Assert-IsolatedTestSession)
    New-Item -ItemType Directory -Path $Directory -Force | Out-Null
    $taskExe=Join-Path $taskBuildDir ($Test+'.exe')
    if(-not (Test-Path -LiteralPath $taskExe)){throw "Missing test binary: $taskExe"}
    $taskWatch=[Diagnostics.Stopwatch]::StartNew()
    # Inherit the runner console without SW_HIDE: Qt must show its test windows.
    $taskProcess=Start-Process -FilePath $taskExe -ArgumentList $Arguments -WorkingDirectory $ProjectRoot -NoNewWindow -PassThru -RedirectStandardOutput "$Directory\console.txt" -RedirectStandardError "$Directory\stderr.txt"
    # Keep the native handle open so PowerShell 5.1 can retrieve the exit code.
    [void]$taskProcess.Handle
    $taskTimedOut=-not $taskProcess.WaitForExit($ProcessTimeoutSeconds*1000)
    if($taskTimedOut){
        $taskProcess.Kill()
        if(-not $taskProcess.WaitForExit(5000)){throw "Timed out process could not be stopped: $($taskProcess.Id); logs: $Directory"}
    }
    $taskCode=if($taskTimedOut){124}else{$taskProcess.ExitCode}
    if($null -eq $taskCode){throw "No exit code was returned for $Test; logs: $Directory"}
    $taskRecord=[pscustomobject]@{test=$Test;style=$taskStyle;scale=$env:QT_SCALE_FACTOR;exitCode=$taskCode;timedOut=$taskTimedOut;seconds=$taskWatch.Elapsed.TotalSeconds;user=$env:USERNAME;session=$taskSession;binarySha256=(Get-FileHash -LiteralPath $taskExe -Algorithm SHA256).Hash;logs=$Directory}
    $taskRecord | ConvertTo-Json | Set-Content -LiteralPath "$Directory\result.json" -Encoding UTF8
    Write-Host "$Test / $taskStyle / scale $env:QT_SCALE_FACTOR : exit $taskCode; logs: $Directory"
    $taskProcess.Dispose()
    return $taskRecord
}
$taskResults=@()
Push-Location -LiteralPath $ProjectRoot
try {
    $env:LOCALCUT_APPEARANCE_BASELINE=$null
    $env:SDL_AUDIODRIVER='dummy'
    $taskStyles=if($Diagnostic -or $Quick){@('windows11')}else{@('windows11','windowsvista','Windows','Fusion')}
    $taskScales=if($Quick){@('1')}else{@('1','1.5','2')}
    foreach($taskStyle in $taskStyles){
        foreach($taskScale in $taskScales){
            $env:QT_SCALE_FACTOR=$taskScale
            $env:LOCALCUT_APPEARANCE_DIR=Join-Path $taskOutputDir "$taskStyle-$taskScale"
            $taskArgs=@('-style',$taskStyle,'-o',('"'+$env:LOCALCUT_APPEARANCE_DIR+'\test.txt,txt"'))
            if($Diagnostic){$taskArgs+='numericMouseKeyboardAndBounds'}
            $taskResults+=Invoke-AppearanceProcess 'appearance-tests' $env:LOCALCUT_APPEARANCE_DIR $taskArgs
            if(-not $Diagnostic -and -not $Quick -and $taskResults[-1].exitCode -ne 0){throw "Appearance matrix failed; see $env:LOCALCUT_APPEARANCE_DIR"}
        }
    }
    if($Quick){
        $taskEditorOutput=Join-Path $taskOutputDir 'editor'
        $taskResults+=Invoke-AppearanceProcess 'editor-tests' $taskEditorOutput @('-o',('"'+$taskEditorOutput+'\test.txt,txt"'))
    }
} finally {
    if(Test-Path -LiteralPath $taskOutputDir){$taskResults | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$taskOutputDir\results.json" -Encoding UTF8}
    foreach($taskName in $taskSaved.Keys){[Environment]::SetEnvironmentVariable($taskName,$taskSaved[$taskName],'Process')}
    Pop-Location
}
if($taskResults | Where-Object {$_.timedOut -or $_.exitCode -ne 0}){throw "Some tests failed. See $taskOutputDir"}
