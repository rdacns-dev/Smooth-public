@echo off
rem Build SmoothRazerBarracudaTray.exe with LLVM-MinGW (winget install MartinStorsjo.LLVM-MinGW.UCRT).
setlocal
where clang++ >nul 2>nul
if errorlevel 1 (
  for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*") do (
    for /d %%E in ("%%D\llvm-mingw*") do set "PATH=%%E\bin;%PATH%"
  )
)
clang++ -std=c++17 -O2 -s -static -municode -mwindows -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE -Wall ^
  -o "%~dp0SmoothRazerBarracudaTray.exe" "%~dp0src\main.cpp" ^
  -lhid -lsetupapi -lshell32 -luser32 -lgdi32 -ladvapi32 -lole32
if errorlevel 1 exit /b 1
echo OK: %~dp0SmoothRazerBarracudaTray.exe


