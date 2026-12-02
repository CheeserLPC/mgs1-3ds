@echo off
setlocal
cd /d "%~dp0"
where python >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Python 3.10+ was not found on PATH.
    echo Install Python from https://www.python.org/downloads/ and check "Add Python to PATH".
    pause
    exit /b 1
)
python build.py %*
set RC=%ERRORLEVEL%
if not "%RC%"=="0" (
    echo.
    echo Build failed with exit code %RC%.
)
pause
exit /b %RC%
