# udp_rate_ladder.ps1 - лестница темпов команд по UDP: на каком темпе прошивка роняет USB3 (мышь + сеть).
# Ступень - udp_soak.exe (GET 0x63, курсор не двигается, окна нет). Первая ступень с обрывом останавливает лестницу:
# после обрыва на 4122 помогало только переподключение платы. База 4122: HANDOFF_UDP_TRACKING_HANG.md, "Серия 2026-11-13".
#
#   .\udp_rate_ladder.ps1 [-Tag fw4181] [-Rates 250,350,510,0] [-Step 300] [-Wait 300] [-Board 192.168.50.175]
#
# -Rates 0 - без паузы (~530/с на 4122). Без -Board плату ищет find_makcu.exe до -Wait секунд, оттуда же версия прошивки.
# Код выхода: 0 - все ступени чисто, 1 - платы нет, 3 - обрыв, прочее - код udp_soak.
param(
    [string]$Tag = "udp",
    [int[]]$Rates = @(250, 350, 510, 0),
    [int]$Step = 300,
    [int]$Wait = 300,
    [string]$Board = ""
)
$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$find = Join-Path $here "..\perfect-transport-udp\find_makcu.exe"
$stamp = Get-Date -Format "yyyyMMdd_HHmm"
$fw = "?"

if (-not $Board) {
    $until = (Get-Date).AddSeconds($Wait)
    Write-Host "ищу плату в сети (до $Wait с)..."
    while (-not $Board) {
        $line = & $find | Where-Object { $_ -match '^\[\+\] \d' } | Select-Object -First 1
        if ($line -match '^\[\+\] (\d+\.\d+\.\d+\.\d+):') {
            $Board = $Matches[1]
            if ($line -match '\| прошивка (\d+)') { $fw = $Matches[1] }
            Write-Host $line
        } elseif ((Get-Date) -ge $until) {
            Write-Host "[-] платы в сети нет"
            exit 1
        } else { Start-Sleep -Seconds 3 }
    }
}

& "$here\..\..\beep.ps1"
$summary = @("плата $Board, прошивка $fw, ступень $Step с, старт $stamp")
$rc = 0
Push-Location $here
try {
    foreach ($r in $Rates) {
        $log = "udp_ladder_${Tag}_${stamp}_$r.log"
        Write-Host "=== $r/с, $Step с -> $log"
        & .\udp_soak.exe --host $Board --op 0x63 --rate $r --dur $Step --log $log | Out-Null
        $code = $LASTEXITCODE
        $txt = @(Get-Content $log -Encoding utf8 -ErrorAction SilentlyContinue)
        # потери: столбец 5 посекундных строк
        $lost = 0
        foreach ($l in $txt) { $c = $l.Split('|'); if ($c.Count -eq 7 -and $c[4].Trim() -match '^\d+$') { $lost += [int]$c[4] } }
        $txt | Where-Object { $_ -match '^\[[!\-]\]|DEVICE через' } | ForEach-Object { Write-Host "  $_" }
        $end = $txt | Where-Object { $_ -match '^итог' } | Select-Object -Last 1
        $summary += "$r/с | код $code | потерь в посекундных строках $lost | $end"
        if ($code -ne 0) {
            $rc = $code
            & "$here\..\..\beep.ps1" -Count 2
            Write-Host "!! ступень $r/с: код $code - лестница остановлена"
            break
        }
        Start-Sleep -Seconds 3
    }
} finally { Pop-Location }
Write-Host "=== итог"
$summary | ForEach-Object { Write-Host $_ }
$summary | Out-File -Encoding utf8 (Join-Path $here "udp_ladder_${Tag}_${stamp}_summary.txt")
exit $rc
