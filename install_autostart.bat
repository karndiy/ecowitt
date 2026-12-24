@echo off
rem Start the dashboard server automatically on Windows.
rem   install_autostart.bat          -> start when you log in (no admin needed)
rem   install_autostart.bat system   -> start at boot before login (run as Administrator)
rem   install_autostart.bat remove   -> remove the task
cd /d "%~dp0"
set TASK=WeatherDashboard
if /i "%~1"=="remove" (
  schtasks /Delete /TN %TASK% /F
  echo Autostart task removed.
  pause & exit /b
)
if not exist venv\Scripts\python.exe (
  python -m venv venv || ( echo Python not found - install it from python.org first & pause & exit /b 1 )
  venv\Scripts\python -m pip install -q -r requirements.txt
)
if not exist server_args.txt echo --source none> server_args.txt
if /i "%~1"=="system" (
  schtasks /Create /TN %TASK% /SC ONSTART /RU SYSTEM /RL HIGHEST /F /TR "cmd /c \"%~dp0run_server.bat\""
) else (
  schtasks /Create /TN %TASK% /SC ONLOGON /F /TR "wscript.exe \"%~dp0run_hidden.vbs\""
)
if errorlevel 1 ( echo Could not create the task. For "system" mode right-click - Run as administrator. & pause & exit /b 1 )
echo.
echo Autostart installed (task %TASK%). Server options: edit server_args.txt
echo Log file: logs\server.log   Starting now...
schtasks /Run /TN %TASK%
echo Open http://localhost:5000
pause
