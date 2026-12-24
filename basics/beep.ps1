# beep.ps1 - тихий сигнал для владельца: 1 - начинаю действие, 2 - нужно действие владельца.
#   & basics\beep.ps1 [-Count 1|2] [-Volume 0.05]     громкость 0..1 (у [console]::beep её нет)
param([int]$Count = 1, [double]$Volume = 0.05)
$rate = 44100; $n = [int]($rate * 0.18); $fade = [int]($rate * 0.01)
$amp = 32767 * [Math]::Min([Math]::Max($Volume, 0.0), 1.0)
$ms = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter($ms)
$w.Write([Text.Encoding]::ASCII.GetBytes("RIFF")); $w.Write([int](36 + $n * 2))
$w.Write([Text.Encoding]::ASCII.GetBytes("WAVEfmt ")); $w.Write([int]16); $w.Write([int16]1); $w.Write([int16]1)
$w.Write([int]$rate); $w.Write([int]($rate * 2)); $w.Write([int16]2); $w.Write([int16]16)
$w.Write([Text.Encoding]::ASCII.GetBytes("data")); $w.Write([int]($n * 2))
for ($i = 0; $i -lt $n; $i++) {
    $k = [Math]::Min(1.0, [Math]::Min($i, $n - 1 - $i) / $fade)   # плавные края, без щелчка
    $w.Write([int16]($amp * $k * [Math]::Sin(2 * [Math]::PI * 1000 * $i / $rate)))
}
$w.Flush()
$p = New-Object Media.SoundPlayer
for ($c = 0; $c -lt $Count; $c++) {
    if ($c) { Start-Sleep -Milliseconds 120 }
    $ms.Position = 0; $p.Stream = $ms; $p.PlaySync()
}
