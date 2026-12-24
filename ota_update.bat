@echo off
rem OTA update ESP8266 over WiFi. Usage: ota_update.bat [ESP_IP]   e.g. ota_update.bat 172.22.1.174
cd /d "%~dp0"
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0ota_update.ps1" %1
pause
