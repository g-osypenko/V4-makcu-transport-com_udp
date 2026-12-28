@echo off
setlocal
REM Build ferrum_test.exe: MinGW-w64 g++, one static exe. The program itself is field_test\km_field_test.cpp with -DFERRUM_FULL.
set "HERE=%~dp0"
where g++ >nul 2>&1 || (echo [-] g++ not found in PATH, need MinGW-w64 e.g. C:\mingw64\bin & exit /b 1)
g++ -std=c++17 -O2 -Wall -Wextra -DFERRUM_FULL "%HERE%..\..\field_test\km_field_test.cpp" -lwinmm -lgdi32 -static -o "%HERE%ferrum_test.exe" || exit /b 1
echo [+] OK: %HERE%ferrum_test.exe
endlocal
