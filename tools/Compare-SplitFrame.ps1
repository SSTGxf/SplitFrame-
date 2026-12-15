param(
    [Parameter(Mandatory)][string]$Bin,
    [string]$GameProcess='azimuth',
    [int]$Source=0,[int]$Fg=1,
    [ValidateRange(10,120)][int]$Seconds=20
)
$ErrorActionPreference='Stop'
$engine=(Resolve-Path (Join-Path $Bin 'Mirage.exe')).Path
$monitor=(Resolve-Path (Join-Path $Bin 'PresentMon.exe')).Path
$game=@(Get-Process -Name $GameProcess | Where-Object MainWindowHandle -ne 0)
if($game.Count -ne 1 -or $Source -eq $Fg){throw 'Select one visible game and two different adapter indices.'}
$folder=(New-Item -ItemType Directory -Path ("SplitFrame-"+(Get-Date -Format yyyyMMdd-HHmmss))).FullName
foreach($test in 'baseline','capture','real','auto','auto720','triple','same'){
    $game[0].Refresh()
    if($game[0].HasExited){throw 'Game closed.'}
    $prefix=Join-Path $folder $test
    $target=if($test -eq 'same'){$Source}else{$Fg}
    $mult= switch($test){real {1} triple {3} default {0}}
    $height=if($test -eq 'auto720'){720}else{540}
    $options=@('--source',$Source,'--fg',$target,'--hwnd',$game[0].MainWindowHandle.ToInt64(),'--duration',$Seconds,'--quality',0,'--base-fps',60,'--transfer-height',$height,'--multiplier',$mult,'--fermi-native','--present-trace',"$prefix.csv")
    if($test -eq 'same'){$options+='--same-adapter-test'}
    if($test -eq 'capture'){$options+='--capture-only'}
    Write-Host "Recording $test"
    $pmArgs=@('--process_name','Mirage.exe','--process_name',($GameProcess+'.exe'),'--v1_metrics','--qpc_time','--output_file',('"'+$prefix+'.display.csv"'),'--session_name',('SplitFrame-'+[guid]::NewGuid().ToString('N')),'--timed',($Seconds+3),'--terminate_after_timed','--no_console_stats')
    $pm=Start-Process -FilePath $monitor -ArgumentList $pmArgs -WindowStyle Hidden -PassThru -RedirectStandardError "$prefix.etw.log"
    try {
        Start-Sleep -Seconds 1
        if($test -eq 'baseline'){Start-Sleep -Seconds $Seconds}
        else {
            & $engine @options | Set-Content "$prefix.log"
            if($LASTEXITCODE -ne 0){throw "Mirage failed in $test. See $prefix.log"}
        }
    } finally {
        if(!$pm.WaitForExit(10000) -or $pm.ExitCode -ne 0 -or !(Test-Path "$prefix.display.csv")){
            Write-Warning "Missing or incomplete ETW evidence for $test. Check $prefix.etw.log"
        }
    }
}
Write-Host "Local traces saved to $folder"
