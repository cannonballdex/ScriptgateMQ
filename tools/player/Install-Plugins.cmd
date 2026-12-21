@echo off
rem Builds and installs the extra Scriptgate MQ plugins. See tools\Install-Plugins.ps1 for details.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\Install-Plugins.ps1" %*
echo.
pause
