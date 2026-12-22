@echo off
setlocal
cd /d "%~dp0"
set EXE=%~dp0build\ninja-release\src\app\open1503.exe
if not exist "%EXE%" set EXE=%~dp0build\msvc\src\app\Release\open1503.exe
if not exist "%EXE%" (
    echo OPEN1503 executable not found at %EXE%.
    echo Build with: cmake --build build\ninja-release --target open1503
    pause
    exit /b 1
)
"%EXE%" %*
