@echo off
setlocal

cd /d "%~dp0.."

call scripts\build_win.bat
if errorlevel 1 exit /b 1

echo Running app...
bin\app.exe %*
exit /b %errorlevel%
