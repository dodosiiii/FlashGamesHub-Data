@echo off
setlocal
cd /d "%~dp0"

where py >nul 2>nul
if not errorlevel 1 (
  py -3 -c "import sys" >nul 2>nul
  if not errorlevel 1 goto run_with_py
)

where python >nul 2>nul
if errorlevel 1 goto missing_python
python -c "import sys; sys.exit(0 if sys.version_info.major == 3 else 1)" >nul 2>nul
if errorlevel 1 goto missing_python
python tools\compile_gui.py
goto finish

:run_with_py
py -3 tools\compile_gui.py
goto finish

:missing_python
echo Python 3 was not found. Install Python and ensure it is available on PATH.
pause
exit /b 1

:finish
set "exit_code=%errorlevel%"
if not "%exit_code%"=="0" pause
exit /b %exit_code%
