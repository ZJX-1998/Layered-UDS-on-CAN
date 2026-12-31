@echo off
setlocal
cd /d "%~dp0"
set "PS=%SystemRoot%\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PS%" set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
echo [ENUMERATE] %~dp0Application\UdsClient.ps1
"%PS%" -NoProfile -NoLogo -File "%~dp0Application\UdsClient.ps1" -Mode Enumerate -Configuration Release -CompareExample
set "RC=%ERRORLEVEL%"
echo [ENUMERATE] Exit code = %RC%
pause
exit /b %RC%
