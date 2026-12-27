@echo off
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%LOCALAPPDATA%\Programs\Smooth\startup.ps1" -Mode Restore
if errorlevel 1 (echo Startup restore failed.) else (echo Previous startup settings restored.)
pause
