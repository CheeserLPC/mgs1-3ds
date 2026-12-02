@echo off
setlocal
cd /d "%~dp0"
where docker >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Docker was not found on PATH.
    echo Install Docker Desktop from https://www.docker.com/products/docker-desktop/
    pause
    exit /b 1
)
echo Building Docker toolchain image (first run only)...
docker build -t mgs1-3ds-builder .
if errorlevel 1 (
    echo [ERROR] Docker image build failed. Make sure Docker Desktop is running.
    pause
    exit /b 1
)
echo Running MGS1 3DS build inside Docker...
docker run --rm -v "%CD%:/work" mgs1-3ds-builder %*
set RC=%ERRORLEVEL%
if not "%RC%"=="0" (
    echo.
    echo Build failed with exit code %RC%.
)
pause
exit /b %RC%
