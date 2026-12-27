@echo off
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%LOCALAPPDATA%\Programs\Smooth\startup.ps1" -Mode Remove
if errorlevel 1 (echo Startup removal failed.) else (echo Smooth startup removed.)
pause
