# Elevated: install hidusbf service exactly as HIDUSBF_AS.INF does (copy sys, kernel service, demand start).
$log = Join-Path $PSScriptRoot 'install_hidusbf_service.log'
Start-Transcript -Path $log -Force | Out-Null
$src = 'C:\Users\gosyp\Downloads\hidusbf_ready\DRIVER\AMD64_AS\hidusbf.sys'
$dst = "$env:SystemRoot\System32\drivers\hidusbf.sys"
$expected = '2F82CDEB36BDAA42EA1933A9B11F3B8E1BDB28E6D3E3DA7E65B4631B3375412D'
$h = (Get-FileHash $src).Hash
"source hash: $h"
if ($h -ne $expected) { "HASH MISMATCH, abort"; Stop-Transcript; exit 1 }
"signature: " + (Get-AuthenticodeSignature $src).Status
Copy-Item $src $dst -Force
"copied: " + (Get-FileHash $dst).Hash
sc.exe create hidusbf type= kernel start= demand error= normal binPath= "System32\drivers\hidusbf.sys" DisplayName= "USB Mouse Rate Adjuster Lower Filter by SweetLow"
"--- query ---"
sc.exe qc hidusbf
"--- test start ---"
sc.exe start hidusbf
Start-Sleep -Milliseconds 500
sc.exe query hidusbf
Stop-Transcript | Out-Null
