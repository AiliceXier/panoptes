@echo off
setlocal
set "A3_PY=D:\esp\tools\python\v5.5.5\venv\Scripts\python.exe"
if not exist "%A3_PY%" (
  echo ESP-IDF v5.5.5 Python was not found at D:\esp.
  echo In an activated ESP-IDF terminal, run:
  echo   python "%~dp0tools\flash_pair.py" --screen-port COM18 --camera-port COM17
  pause
  exit /b 1
)
"%A3_PY%" "%~dp0tools\flash_pair.py" %*
set "A3_RESULT=%ERRORLEVEL%"
pause
exit /b %A3_RESULT%
