@echo off
rem Gathers the co-op game's log files into one zip on your Desktop, to send with a bug report.
rem The logs are in the Logs folder next to this file (and, if that folder could not be written, in your profile).
rem Optional first argument: the profile suffix the launchers were given (testing several copies on one PC).
setlocal EnableExtensions
title MechCommander Redux Co-op - Collect logs

set "HERE=%~dp0"
set "PROFILE=%APPDATA%\MechCommanderCoop%~1"
set "OUT=%TEMP%\MechCommanderCoop-logs.zip"

echo.
echo  Collecting the co-op game logs from:
echo    "%HERE%Logs"
echo.

rem The folders go to PowerShell as environment variables, not inside its command: a folder or Windows user name with
rem an apostrophe in it ended the quoted text there. No folder name inside a bracketed block either (a ")" ends it).
set "MCC_LOGS=%HERE%Logs"
set "MCC_PROFILE=%PROFILE%"
set "MCC_OUT=%OUT%"
if exist "%OUT%" del /q "%OUT%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$t = Join-Path $env:TEMP 'MCCoopLogs'; Remove-Item -LiteralPath $t -Recurse -Force -ErrorAction SilentlyContinue; New-Item -ItemType Directory $t | Out-Null; $p = $env:MCC_PROFILE; if (Test-Path -LiteralPath $env:MCC_LOGS) { Copy-Item -LiteralPath $env:MCC_LOGS (Join-Path $t 'Logs') -Recurse }; if (Test-Path -LiteralPath (Join-Path $p 'logs')) { Copy-Item -LiteralPath (Join-Path $p 'logs') (Join-Path $t 'profile-logs') -Recurse }; if (Test-Path -LiteralPath (Join-Path $p 'coop-deployment.log')) { Copy-Item -LiteralPath (Join-Path $p 'coop-deployment.log') $t }; if (-not (Get-ChildItem -LiteralPath $t)) { Write-Host '  There are no logs yet: the game has not been run from this PC.'; exit 2 }; Compress-Archive -Path (Join-Path $t '*') -DestinationPath $env:MCC_OUT -Force; $d = [Environment]::GetFolderPath('Desktop'); Copy-Item -LiteralPath $env:MCC_OUT (Join-Path $d 'MechCommanderCoop-logs.zip') -Force; Write-Host ('  Done: ' + (Join-Path $d 'MechCommanderCoop-logs.zip')); Remove-Item -LiteralPath $t -Recurse -Force"
if not errorlevel 1 goto zipped
echo.
echo  Could not make the zip. You can send the files in
echo    "%HERE%Logs"
echo  by hand instead.
pause
exit /b 1
:zipped
echo.
echo  Send that zip file with a note of what you were doing when the problem happened.
echo  (The logs hold your game folder's path, your Windows user name, the player names and,
echo   on a PC that joined a game, the host's address. Nothing else personal.)
echo.
pause
exit /b 0
