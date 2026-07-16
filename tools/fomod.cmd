@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0fomod.ps1" %*
exit /b %ERRORLEVEL%
