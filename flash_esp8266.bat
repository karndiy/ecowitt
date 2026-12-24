@echo off
rem Flash ESP8266 firmware. Usage: flash_esp8266.bat [COMx]   (default COM8)
cd /d "%~dp0"
chcp 65001 >nul
set PORT=%1
if "%PORT%"=="" set PORT=COM8
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash_esp8266.ps1" -Port %PORT%
pause
