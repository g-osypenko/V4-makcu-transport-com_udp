@echo off
setlocal
REM Build makcu_usb_check.exe: MinGW-w64 g++, one static exe, no other files needed.
set "HERE=%~dp0"
where g++ >nul 2>&1 || (echo [-] g++ not found in PATH, need MinGW-w64 e.g. C:\mingw64\bin & exit /b 1)
g++ -std=c++17 -O2 -Wall -Wextra "%HERE%makcu_usb_check.cpp" -lsetupapi -lcfgmgr32 -static -o "%HERE%makcu_usb_check.exe" || exit /b 1
echo [+] OK: %HERE%makcu_usb_check.exe
endlocal
