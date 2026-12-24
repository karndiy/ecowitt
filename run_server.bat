@echo off
rem Run the dashboard server forever (restarts after a crash). Used by install_autostart.bat.
rem Server options: edit server_args.txt (one line), e.g.  --source none --ingest-token mysecret
cd /d "%~dp0"
if not exist venv\Scripts\python.exe (
  python -m venv venv
  venv\Scripts\python -m pip install -q -r requirements.txt
)
if not exist server_args.txt echo --source none> server_args.txt
:loop
set /p ARGS=<server_args.txt
venv\Scripts\python app.py %ARGS% --log-file logs\server.log
ping -n 11 127.0.0.1 >nul
goto loop
