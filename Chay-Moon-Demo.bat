@echo off
setlocal
title Moon Demo
cd /d "%~dp0"
set "DASHBOARD=firmware\kt_firmware\head-demo\tools\moon_desktop_dashboard.py"
where py >nul 2>nul
if errorlevel 1 (
    python "%DASHBOARD%" %*
) else (
    py -3 "%DASHBOARD%" %*
)
set "RESULT=%errorlevel%"
if not "%RESULT%"=="0" pause
exit /b %RESULT%
