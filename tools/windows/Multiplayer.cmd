@echo off
setlocal DisableDelayedExpansion
cd /d "%~dp0" || exit /b 1
if not exist "rtv.exe" goto missing
if not exist "data\image_08810000.bin" goto missing
if not exist "data\font.ttf" goto missing
if not exist "extracted\PSP_GAME\USRDIR\lua.res" goto missing
echo Roads to Victory - two players
echo Use a trusted LAN or a private VPN. Enter the OTHER player's IPv4.
echo.
choice /c 12 /n /m "Player 1 (create) or 2 (join)? "
if errorlevel 3 exit /b 1
if errorlevel 2 (
  set "RTV_PLAYER=2"
  set "RTV_NAME=Guest"
) else (
  set "RTV_PLAYER=1"
  set "RTV_NAME=Host"
)
:address
set "RTV_PEER="
set /p "RTV_PEER=Other player's IPv4 address: "
if not defined RTV_PEER goto address
echo.
if "%RTV_PLAYER%"=="1" echo Choose Multiplayer, then Create Game. Press Enter once both players appear.
if "%RTV_PLAYER%"=="2" echo Choose Multiplayer, then Join Game and select the host.
rtv.exe
if errorlevel 1 pause
exit /b
:missing
echo Missing game files. Extract the whole ZIP before running this launcher.
pause
exit /b 1
