@echo off
setlocal
cd /d "%~dp0"
where py >nul 2>nul
if %errorlevel%==0 (
  py -3 tools\compile_gui.py
) else (
  python tools\compile_gui.py
)
if errorlevel 1 pause
