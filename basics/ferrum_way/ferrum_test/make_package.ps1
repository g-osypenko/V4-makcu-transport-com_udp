# Builds ferrum_test.zip for a Ferrum owner: program, instructions, sources. Run build.bat first.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$basics = Split-Path (Split-Path $here)
$tmp = Join-Path $env:TEMP ('ferrum_pkg_' + [guid]::NewGuid().ToString('N'))
$root = Join-Path $tmp 'ferrum_test'
function Add-File($from, $to) {
    $dst = Join-Path $root $to
    New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
    Copy-Item $from $dst
}
Add-File "$here\ferrum_test.exe" 'ferrum_test.exe'
Add-File "$here\READ_ME_FIRST.txt" 'READ_ME_FIRST.txt'
foreach ($f in 'ferrum_way\ferrum_test\ferrum_stages.h', 'ferrum_way\ferrum_test\build.bat', 'field_test\km_field_test.cpp',
    'ferrum_way\perfect-transport-ferrum\ferrum_emulator.h', 'ferrum_way\perfect-transport-ferrum\ferrum_km_transport.h',
    'km_way\perfect-transport-km\board_emulator.h', 'km_way\perfect-transport-km\km_transport.h',
    'km_way\firmware\km_board\km_core.h') { Add-File "$basics\$f" "source\$f" }
Compress-Archive -Path $root -DestinationPath "$here\ferrum_test.zip" -Force
Remove-Item -Recurse -Force $tmp
Get-Item "$here\ferrum_test.zip" | Select-Object Name, Length
