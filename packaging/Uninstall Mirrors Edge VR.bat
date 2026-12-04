@echo off
title Mirror's Edge VR - Uninstaller
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Uninstall
if errorlevel 1 (
    echo.
    pause
)
