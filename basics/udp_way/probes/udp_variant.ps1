# Дождаться платы по UDP и прогнать хвост инжекта и/или --stress с заданным периодом команд. Окна стартуют по клику.
#   .\udp_variant.ps1 -Name inj_p0 -Period 0 -Load inject [-Tail] [-Step 300] [-Burst 200,300] [-Hand]
param([string]$Name, [int]$Period = 0, [string]$Load = "inject", [switch]$Tail, [int]$Step = 300, [string]$Burst = "", [switch]$Hand, [int]$Wait = 900)
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = "udp_var_${Name}_$(Get-Date -Format 'yyyyMMdd_HHmm')"
Push-Location $here
try {
    $until = (Get-Date).AddSeconds($Wait); $line = $null
    while (-not $line) {
        $line = & ..\perfect-transport-udp\find_makcu.exe | Where-Object { $_ -match '^\[\+\] \d' } | Select-Object -First 1
        if (-not $line) { if ((Get-Date) -ge $until) { "[-] платы в сети нет"; exit 1 }; Start-Sleep -Seconds 3 }
    }
    "$(Get-Date -Format T) $line"
    Start-Sleep -Seconds 3
    if ($Tail) {
        & "$here\..\..\beep.ps1"
        & .\track_test.exe --cmdperiod $Period --inject 3 --dur 300,1000,3000 | Out-File -Encoding utf8 "${out}_tail.txt"
        "хвост: код $LASTEXITCODE"
    }
    & "$here\..\..\beep.ps1"
    $a = @("--cmdperiod", "$Period", "--stress", "$Step", "--load", $Load, "--slog", "${out}_stress.log")
    if ($Hand) { $a += "--hand" }
    if ($Burst) { $a += @("--burst", $Burst) }
    & .\track_test.exe @a | Out-File -Encoding utf8 "${out}_stress.txt"
    $rc = $LASTEXITCODE
    "$(Get-Date -Format T) stress: код $rc"
    Get-Content "${out}_stress.txt" -Encoding utf8 -Tail 14
    & "$here\..\..\beep.ps1" -Count 2
    exit $rc
} finally { Pop-Location }
