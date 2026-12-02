# mouse_night.ps1 - ночной прогон мыши MAKCU по COM: опрос позиции 0x63 1000/с + инжект 500/с,
# после пропажи и возврата мыши инжект 250/с. Мышь на 1000 Гц (G HUB), ресивер в USB3 платы.
# Движение по умолчанию MOVE 0x18 - через интерполятор платы (как km.move), -Move raw - raw 0x69 мимо интерполятора.
# Интерполяцию (0x1F) скрипт по умолчанию НЕ трогает, только читает и печатает. 0 = интерполяция выключена.
# Запуск: powershell -ExecutionPolicy Bypass -File .\mouse_night.ps1 [-Hours 8] [-Interp 0..100|auto] [-InjEvery "2,4"] [-Move interp|raw] [-NoGetpos]
param(
    [double]$Hours = 8,
    [string]$Interp = '',         # пусто - оставить как есть; задать явно, только если нужно сменить (на сессию, в NOR не пишется)
    [string]$InjEvery = '2,4',    # мс между move(): 2 = 500/с, затем 4 = 250/с
    [ValidateSet('interp','raw')][string]$Move = 'interp',  # interp = MOVE 0x18 через интерполятор (0x1F), raw = 0x69 мимо него
    [switch]$NoGetpos,           # без опроса позиции 0x63 (сенсор мыши не отслеживается)
    [string]$Phases = ''         # фазы подряд, один клик: "SEC:LOAD[:EVERY[:0..100|auto|cal]];..." (track_bench.h, --phases);
                                 # задано - -Hours/-Move/-InjEvery/-NoGetpos не действуют
)
Set-Location $PSScriptRoot
function Beep1 { [console]::beep(1000, 180) }
function Beep2 { [console]::beep(1000, 180); Start-Sleep -Milliseconds 120; [console]::beep(1000, 180) }

$busy = Get-Process | Where-Object { $_.ProcessName -match '^(track_test|controls_test|pad_|mouse_drop|example_)' }
if ($busy) { Write-Host "[-] COM5 может быть занят: $($busy.ProcessName -join ', ') - закройте и запустите снова"; Beep2; exit 1 }

& .\switch_ch343_driver.ps1 -Status
if ($Interp -ne '') { $info = (& .\mouse_interp.exe --set $Interp 2>&1) -join "`n" }
else { $info = (& .\mouse_interp.exe 2>&1) -join "`n" }
Write-Host $info
if ($info -notmatch '0x04\): (\d+)') { Write-Host "[-] плата не ответила по COM5"; Beep2; exit 1 }
if ($info -match 'kinds \(0x02\): 00') {
    Write-Host "[-] плата не видит мышь: вставьте ресивер Lightspeed в USB3 платы (донгл геймпада вынуть) и запустите снова"
    Beep2; exit 1
}

$stamp = Get-Date -Format 'yyyyMMdd_HHmm'
$log = "stress_mouse_night_$stamp.log"
$sec = [int]($Hours * 3600)
$load = if ($Move -eq 'interp') { 'interp' } else { 'inject' }
if (-not $NoGetpos) { $load += ',getpos' }
if ($Phases) { Write-Host "[i] фазы: $Phases" } else { Write-Host "[i] движение: $Move ($load)" }
Write-Host "[i] журнал: $PSScriptRoot\$log"
Write-Host "[i] кликните в окно теста (ждёт 300 с), потом мышь НЕ ТРОГАТЬ; Esc - досрочно"
Beep1; Beep2
if ($Phases) { & .\track_test_com.exe --phases $Phases --slog $log }
else { & .\track_test_com.exe --stress $sec --load $load --injevery $InjEvery --slog $log }
$rc = $LASTEXITCODE
Write-Host "[i] код выхода $rc (0 - прогон прошёл, 3 - обрыв COM)"
Get-Content $log -Encoding UTF8 | Select-String -Pattern 'МЫШЬ|ОБРЫВ|ФАЗА|0x1F|итог|мышь:' | ForEach-Object { $_.Line }
