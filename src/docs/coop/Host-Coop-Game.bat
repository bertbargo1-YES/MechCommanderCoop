@echo off
rem MechCommander Redux co-op campaign (two or three players): HOST launcher.
rem Run this on the machine that hosts. The other players run Join-Coop-Game.bat.
rem Optional first argument: a profile suffix, so several copies can run on one PC for testing.
setlocal EnableExtensions
title MechCommander Redux Co-op - Host

set "HERE=%~dp0"
set "PROFILE=%APPDATA%\MechCommanderCoop%~1"
set "CFG=%PROFILE%\launcher-host.cfg"
set "GAMEDIR="
set "PLAYERS=3"
set "MYNAME="
set "P2NAME="
set "P3NAME="
set "PORT=28800"
set "DROPZONES=C"
set "AIRSTRIKES=C"

if not exist "%HERE%MCRedux-COOP.exe" (
    echo MCRedux-COOP.exe is not in the same folder as this file. Keep all the co-op files together.
    pause
    exit /b 1
)
if not exist "%PROFILE%" mkdir "%PROFILE%"
if exist "%CFG%" for /f "usebackq tokens=1,* delims==" %%A in ("%CFG%") do set "%%A=%%B"

echo.
echo  MechCommander Redux - co-op campaign (HOST)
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

rem ---- How many players, and their names ----
echo  The campaign is for two or three players: you (the host) and one or two friends.
echo  Each friend must type their own name exactly as you type it here when they run
echo  Join-Coop-Game.bat. Letters, digits, spaces, - and _ only; 15 at most.
echo.
:askcount
set "ASK="
set /p "ASK=  How many players, counting you (2 or 3) [%PLAYERS%]: "
if defined ASK set "PLAYERS=%ASK%"
if "%PLAYERS%"=="2" goto countok
if "%PLAYERS%"=="3" goto countok
echo   Type 2 or 3.
set "PLAYERS=3"
goto askcount
:countok
:askme
set "ASK="
set /p "ASK=  Your name [%MYNAME%]: "
if defined ASK set "MYNAME=%ASK%"
call :checkname MYNAME || goto askme
:askp2
set "ASK="
set /p "ASK=  Player 2 name [%P2NAME%]: "
if defined ASK set "P2NAME=%ASK%"
call :checkname P2NAME || goto askp2
if "%PLAYERS%"=="2" goto namesdone
:askp3
set "ASK="
set /p "ASK=  Player 3 name [%P3NAME%]: "
if defined ASK set "P3NAME=%ASK%"
call :checkname P3NAME || goto askp3
:namesdone
if /i "%MYNAME%"=="%P2NAME%" goto samenames
if "%PLAYERS%"=="2" goto namesok
if /i "%MYNAME%"=="%P3NAME%" goto samenames
if /i "%P2NAME%"=="%P3NAME%" goto samenames
goto namesok
:samenames
echo.
echo  The names must all be different.
echo.
goto askme
:namesok

rem ---- Options (Enter keeps the choice in brackets) ----
echo.
echo  Drop zones:
echo    C = co-op: three full lances of four, each player with their own lance, near the mission's zones.
echo    B = base game: only the drop slots the mission had in single player, at its own zones.
echo        Any player may fill any free slot, first come, first served (MIS0101 has just three).
:askzones
set "ASK="
set /p "ASK=  Drop zones, C or B [%DROPZONES%]: "
if defined ASK set "DROPZONES=%ASK%"
if /i "%DROPZONES%"=="C" goto zonesok
if /i "%DROPZONES%"=="B" goto zonesok
echo   Type C or B.
set "DROPZONES=C"
goto askzones
:zonesok
echo.
echo  Enemy airstrikes:
echo    C = the Clan's own airstrike (a strafing run, 5 damage a hit), as in single player.
echo    P = the players' artillery instead (a barrage, 20 damage a hit), as co-op did before.
:askstrikes
set "ASK="
set /p "ASK=  Enemy airstrikes, C or P [%AIRSTRIKES%]: "
if defined ASK set "AIRSTRIKES=%ASK%"
if /i "%AIRSTRIKES%"=="C" goto strikesok
if /i "%AIRSTRIKES%"=="P" goto strikesok
echo   Type C or P.
set "AIRSTRIKES=C"
goto askstrikes
:strikesok
set "OPTIONS="
if /i "%DROPZONES%"=="B" set "OPTIONS=%OPTIONS% -coop-base-dropzones"
if /i "%AIRSTRIKES%"=="P" set "OPTIONS=%OPTIONS% -coop-enemy-player-strikes"

rem ---- Save what was typed, for next time ----
rem "set NAME" writes NAME=value whatever characters the value holds. Written with echo, a folder name with an
rem ampersand in it was cut there and the rest of it was run as a command.
>"%CFG%" set GAMEDIR
>>"%CFG%" set PLAYERS
>>"%CFG%" set MYNAME
>>"%CFG%" set P2NAME
>>"%CFG%" 2>nul set P3NAME
>>"%CFG%" set PORT
>>"%CFG%" set DROPZONES
>>"%CFG%" set AIRSTRIKES

rem ---- The campaign: continue the saved one, or start a new one ----
set "SAVEDIR=%PROFILE%\data\savegame"
set "SAVEFILE=%SAVEDIR%\CoopCampaign.sav"
if not exist "%SAVEDIR%" mkdir "%SAVEDIR%"
if not exist "%SAVEFILE%" goto newcampaign
echo.
echo  A co-op campaign file already exists on this PC. The game does not save by itself: save from the main menu.
set "CH="
set /p "CH=  Continue it (C), or start a brand new campaign (N)? [C]: "
if /i "%CH%"=="N" goto newcampaign
goto launch

:newcampaign
rem No folder name inside a bracketed block below: cmd reads a block whole, and a ")" in the name (as in
rem "Program Files (x86)") ended the block early and stopped this file with "... was unexpected at this time".
if exist "%SAVEFILE%" copy /y "%SAVEFILE%" "%SAVEDIR%\CoopCampaign-previous.sav" >nul
if exist "%GAMEDIR%\DATA\SAVEGAME\START0.PKK" goto havestart
echo.
echo  Could not find the campaign's start file:
echo    "%GAMEDIR%\DATA\SAVEGAME\START0.PKK"
echo  Is this the MechCommander Gold folder?
pause
exit /b 1
:havestart
copy /y "%GAMEDIR%\DATA\SAVEGAME\START0.PKK" "%SAVEFILE%" >nul
if not errorlevel 1 goto launch
echo.
echo  Could not create the campaign save in:
echo    "%SAVEDIR%"
pause
exit /b 1

:launch
set SLOTS=-slot "%MYNAME%" 1 0 -slot "%P2NAME%" 1 1
if "%PLAYERS%"=="3" set SLOTS=%SLOTS% -slot "%P3NAME%" 1 2
echo.
echo  Starting the host. Your friends join with the address below, on port %PORT%:
echo.
echo    On the same network (LAN):
for /f "tokens=2 delims=:" %%I in ('ipconfig ^| findstr /c:"IPv4"') do echo      %%I
echo    Over the internet: your public IP address, with TCP port %PORT% forwarded to this PC,
echo      or use a VPN such as Tailscale or ZeroTier and give them your VPN address.
echo.
if "%PLAYERS%"=="2" echo  Waiting for %P2NAME% to join; the game goes to the Mech Bay by itself once they are in.
if "%PLAYERS%"=="3" echo  Waiting for %P2NAME% and %P3NAME% to join; the game goes to the Mech Bay by itself once all three are in.
echo  If Windows asks about the firewall, allow MCRedux-COOP.exe.
if /i "%DROPZONES%"=="B" echo  Drop zones: the base game's (any player may fill any of the mission's own slots).
if /i "%AIRSTRIKES%"=="P" echo  Enemy airstrikes: the players' artillery.
echo.
start "" "%HERE%MCRedux-COOP.exe" --no-console --log-dir "%HERE%Logs" -d "%GAMEDIR%" --user "%PROFILE%" -host %PORT% -player "%MYNAME%" -session "MechCommander Co-op" -maxplayers %PLAYERS% -coop-campaign CoopCampaign auto %SLOTS%%OPTIONS%
timeout /t 8 >nul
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
