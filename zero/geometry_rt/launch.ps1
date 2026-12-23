param([ValidateSet('Test','Vanilla')][string]$Mode='Test',[string]$GameExe)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot
if($Mode -eq 'Vanilla'){
    if(-not $GameExe -or -not (Test-Path -LiteralPath $GameExe -PathType Leaf)){throw 'Provide a clean Prey executable with -GameExe. Existing third-party DLLs are not disabled.'}
    Start-Process -FilePath $GameExe -WorkingDirectory (Split-Path $GameExe)
    return
}
$log=Join-Path $root 'build\geometry-validation.log'
& "$PSScriptRoot\build.cmd" 2>&1 | Tee-Object -FilePath $log
if($LASTEXITCODE -ne 0){throw "Validation failed. Send $log"}
Write-Host "Validation complete: $log (not an in-game RT launch)"
