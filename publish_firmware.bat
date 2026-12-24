@echo off
rem Compile firmware and publish it to firmware_bin\ so ESP v2.8+ can auto-update from the server
cd /d "%~dp0"
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0publish_firmware.ps1"
pause
