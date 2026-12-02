@echo off
rem MechCommander Redux co-op campaign (two or three players): JOIN launcher.
rem Run this on the machines of the friends joining the host (who runs Host-Coop-Game.bat).
rem Optional first argument: a profile suffix, so several copies can run on one PC for testing.
setlocal EnableExtensions
title MechCommander Redux Co-op - Join

set "HERE=%~dp0"
set "PROFILE=%APPDATA%\MechCommanderCoop%~1"
set "CFG=%PROFILE%\launcher-join.cfg"
set "GAMEDIR="
set "MYNAME="
set "HOSTADDR="

if not exist "%HERE%MCRedux-COOP.exe" (
    echo MCRedux-COOP.exe is not in the same folder as this file. Keep all the co-op files together.
    pause
    exit /b 1
)
if not exist "%PROFILE%" mkdir "%PROFILE%"
if exist "%CFG%" for /f "usebackq tokens=1,* delims==" %%A in ("%CFG%") do set "%%A=%%B"

echo.
echo  MechCommander Redux - co-op campaign (JOIN)
echo  ===========================================
echo.

rem ---- Your MechCommander Gold folder ----
:findgame
if defined GAMEDIR if exist "%GAMEDIR%\SYSTEM.CFG" goto gamefound
if exist "%HERE%SYSTEM.CFG" (
    set "GAMEDIR=%HERE:~0,-1%"
    goto gamefound
)
echo  Where is your MechCommander Gold folder (the one containing SYSTEM.CFG and MCX.EXE)?
echo  You can drag the folder onto this window.
set "GAMEDIR="
set /p "GAMEDIR=  Game folder: "
if not defined GAMEDIR goto findgame
set "GAMEDIR=%GAMEDIR:"=%"
if "%GAMEDIR:~-1%"=="\" set "GAMEDIR=%GAMEDIR:~0,-1%"
if not exist "%GAMEDIR%\SYSTEM.CFG" (
    echo.
    echo  That folder has no SYSTEM.CFG in it. Try again.
    echo.
    set "GAMEDIR="
)
goto findgame
:gamefound

rem ---- Your name: exactly as the host typed it ----
echo  Type your name exactly as the host typed it (the host chose the three names).
echo.
:askme
set "ASK="
set /p "ASK=  Your name [%MYNAME%]: "
if defined ASK set "MYNAME=%ASK%"
call :checkname MYNAME || goto askme

rem ---- The host's address ----
echo.
echo  Ask the host for the address. Type it like 192.168.1.10 or 203.0.113.5:28800
echo  (the port is 28800 unless the host says otherwise).
:askhost
set "ASK="
set /p "ASK=  Host address [%HOSTADDR%]: "
if defined ASK set "HOSTADDR=%ASK%"
if not defined HOSTADDR goto askhost
set "HOSTADDR=%HOSTADDR:"=%"
rem No port typed (no colon in it): the usual one.
if "%HOSTADDR::=%"=="%HOSTADDR%" set "HOSTADDR=%HOSTADDR%:28800"

rem "set NAME" writes NAME=value whatever characters the value holds. Written with echo, a folder name with an
rem ampersand in it was cut there and the rest of it was run as a command.
>"%CFG%" set GAMEDIR
>>"%CFG%" set MYNAME
>>"%CFG%" set HOSTADDR

echo.
echo  Joining "%HOSTADDR%" as %MYNAME%. The host must already have started the game.
echo  If Windows asks about the firewall, allow MCRedux-COOP.exe.
echo.
start "" "%HERE%MCRedux-COOP.exe" --no-console --log-dir "%HERE%Logs" -d "%GAMEDIR%" --user "%PROFILE%" -join "%HOSTADDR%" -player "%MYNAME%" -session "MechCommander Co-op"
timeout /t 5 >nul
exit /b 0

rem ---- checks a name variable (its name is the argument): 1-15 characters of A-Z a-z 0-9 space _ - ----
:checkname
if not defined %1 exit /b 1
set %1 | findstr /r /c:"^%1=.*[^A-Za-z0-9 _-]" >nul
if not errorlevel 1 (
    echo   Use letters, digits, spaces, - and _ only.
    exit /b 1
)
call set "TMP15=%%%1:~15%%"
if defined TMP15 (
    echo   Fifteen characters at most.
    exit /b 1
)
exit /b 0
