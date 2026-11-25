# sweep_render.ps1 - sweep one renderer parameter (board smoothing Off) in the offline simulator pad_render_sim.exe.
# ASCII only on purpose: Windows PowerShell 5.1 reads a .ps1 without BOM as ANSI.
#
#   .\sweep_render.ps1 -Name tremor_rms_per_speed -Values 0.2,0.4,0.6 [-Base "raw_lsb=70","adc_hysteresis_lsb=0.3"] [-Seeds 8]
#
# Default (1000 Hz, data\rec2): W1 sum to the live hand on three fragments
#   aim 17.5..24.5 s (tuned on it), aim2 15.5..22.5 s, circle 6..13 s (check), their mean,
#   and on the aim fragment: hold_rate, delta_ac_lag1, tracking error (units).
# Live hand on aim: hold_rate 0.658, delta_ac_lag1 0.686.
#
# 250 Hz controller (hidusbf 250 on the clone, 2026-11-25): -Rate250 = -Prefix data\rec250 -Period 4000 -Src xinput and
# fragments aim 16..27.5, aim2 27.5..39, circle 6..14. -Decim K - renderer runs inside at Period/K (sim --decim);
# -Pair A - output samples at internal steps A, 2K-A (sim --pair; hidusbf pairs: -Decim 4 -Pair 1).
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][double[]]$Values,
    [string[]]$Base = @(),
    [int]$Seeds = 8,
    [switch]$Rate250,
    [string]$Prefix = 'data\rec2',
    [int]$Period = 1000,
    [string]$Src = 'board',
    [int]$Decim = 1,
    [int]$Pair = 0
)
$frags = @(@('aim', 17.5, 7), @('aim2', 15.5, 7), @('circle', 6, 7))
if ($Rate250) {
    $Prefix = 'data\rec250'; $Period = 4000; $Src = 'xinput'
    $frags = @(@('aim', 16, 11.5), @('aim2', 27.5, 11.5), @('circle', 6, 8))
}
$inv = [System.Globalization.CultureInfo]::InvariantCulture
"{0,-24} {1,7} {2,7} {3,7} {4,7} | {5,6} {6,6} {7,6}" -f $Name, 'aim', 'aim2', 'circle', 'mean', 'hold', 'lag1', 'err'
foreach ($v in $Values) {
    $sums = @()
    $hold = ''; $lag1 = ''; $err = ''
    foreach ($f in $frags) {
        $a = @($Prefix, $f[1].ToString($inv), $f[2].ToString($inv), '--seeds', $Seeds, '--period', $Period, '--src', $Src, '--decim', $Decim, '--pair', $Pair) + $Base + @("$Name=" + $v.ToString($inv))
        $line = (& .\pad_render_sim.exe @a | Where-Object { $_ -like 'SUM *' })
        if ($line -match 'render=([0-9.]+) hold=([0-9.]+) lag1=([-0-9.]+) lagms=\S+ err=([0-9.]+)') {
            $sums += [double]::Parse($Matches[1], $inv)
            if ($f[0] -eq 'aim') { $hold = $Matches[2]; $lag1 = $Matches[3]; $err = $Matches[4] }
        } else { $sums += [double]::NaN }
    }
    "{0,-24} {1,7:F3} {2,7:F3} {3,7:F3} {4,7:F3} | {5,6} {6,6} {7,6}" -f $v.ToString($inv), $sums[0], $sums[1], $sums[2], (($sums | Measure-Object -Average).Average), $hold, $lag1, $err
}
