@echo off
setlocal
REM Build km_field_test.exe: MinGW-w64 g++, one static exe.
set "HERE=%~dp0"
where g++ >nul 2>&1 || (echo [-] g++ not found in PATH, need MinGW-w64 e.g. C:\mingw64\bin & exit /b 1)
g++ -std=c++17 -O2 -Wall -Wextra "%HERE%km_field_test.cpp" -lwinmm -lgdi32 -static -o "%HERE%km_field_test.exe" || exit /b 1
echo [+] OK: %HERE%km_field_test.exe
endlocal
