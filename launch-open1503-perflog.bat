@echo off
rem Same as launch-open1503.bat, plus a frame log of the session: every 2 s a [perf] summary
rem (fps, frame-time percentiles, stage split) and every frame over 33 ms as a [slow] line,
rem written to build\perf\play_session.log (overwritten each launch).
setlocal
cd /d "%~dp0"
set EXE=%~dp0build\ninja-release\src\app\open1503.exe
if not exist "%EXE%" set EXE=%~dp0build\msvc\src\app\Release\open1503.exe
if not exist "%EXE%" (
    echo OPEN1503 executable not found at %EXE%.
    pause
    exit /b 1
)
if not exist "%~dp0build\perf" mkdir "%~dp0build\perf"
set OPEN1503_PERF=1
"%EXE%" %* 2> "%~dp0build\perf\play_session.log"
