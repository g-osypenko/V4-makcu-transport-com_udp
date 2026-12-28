@echo off
rem Build the medius gamepad reference self-check. MinGW-w64 in C:\mingw64\bin. Run from PowerShell: .\build.bat
rem medius.h and medius_capi.dll (official 3.6.0 release, see README) must be in this folder.
setlocal
set PATH=C:\mingw64\bin;%PATH%
g++ -std=c++17 -O2 -Wall -Wextra pad_controls_medius.cpp medius_capi.dll -lgdi32 -lwinmm -static -o pad_controls_medius.exe || exit /b 1
echo OK
