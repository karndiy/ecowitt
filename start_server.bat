@echo off
rem Start dashboard server. Extra args are passed to app.py, e.g.: start_server.bat --source demo
cd /d "%~dp0"
if not exist venv\Scripts\python.exe (
  python -m venv venv
  if errorlevel 1 ( echo Python not found - install from python.org first & pause & exit /b 1 )
)
venv\Scripts\python -m pip install -q -r requirements.txt
if "%~1"=="" ( venv\Scripts\python app.py --source none ) else ( venv\Scripts\python app.py %* )
pause
