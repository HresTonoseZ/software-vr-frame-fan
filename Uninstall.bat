@echo off
chcp 65001 >nul
title Uninstall FrameFan
echo Remove FrameFan from the Steam Frame
echo ===================================
echo Removes FrameFan and every file it created, settings included.
echo SteamOS's own controller runs the fan again. The password removes the fan service at once
echo (without it, the fan service removes itself within a minute).
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0packaging\deploy.ps1" -Uninstall %*
echo.
if errorlevel 1 (echo Uninstall FAILED, see the messages above.) else (echo Done.)
pause
