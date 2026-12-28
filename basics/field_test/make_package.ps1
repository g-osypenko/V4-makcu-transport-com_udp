# Builds km_field_test.zip for helpers: program, instructions, Arduino sketch, sources. Run build.bat first.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$basics = Split-Path $here
$tmp = Join-Path $env:TEMP ('kmft_pkg_' + [guid]::NewGuid().ToString('N'))
$root = Join-Path $tmp 'km_field_test'
function Add-File($from, $to) {
    $dst = Join-Path $root $to
    New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
    Copy-Item $from $dst
}
Add-File "$here\km_field_test.exe" 'km_field_test.exe'
Add-File "$here\READ_ME_FIRST.txt" 'READ_ME_FIRST.txt'
foreach ($f in 'km_board.ino', 'km_core.h') { Add-File "$basics\km_way\firmware\km_board\$f" "arduino\km_board\$f" }
foreach ($f in 'field_test\km_field_test.cpp', 'field_test\build.bat', 'ferrum_way\perfect-transport-ferrum\ferrum_emulator.h',
    'ferrum_way\perfect-transport-ferrum\ferrum_km_transport.h', 'km_way\perfect-transport-km\board_emulator.h',
    'km_way\perfect-transport-km\km_transport.h', 'km_way\firmware\km_board\km_core.h') { Add-File "$basics\$f" "source\$f" }
Compress-Archive -Path $root -DestinationPath "$here\km_field_test.zip" -Force
Remove-Item -Recurse -Force $tmp
Get-Item "$here\km_field_test.zip" | Select-Object Name, Length
