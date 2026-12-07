@echo off
setlocal
rem Castle Coop Android Pack Builder (Windows): builds the Android game from your own game
rem packages. Drag the folder with your packages (the one holding 58410A7A and Cache) onto this
rem file, or double-click it and type the folder.
title Castle Coop Android Pack Builder
set "HERE=%~dp0"
set "SRC=%~1"
if not exist "%SystemRoot%\System32\msvcp140_atomic_wait.dll" (
  echo This tool needs the Microsoft Visual C++ Redistributable ^(x64^).
  echo Get it from https://aka.ms/vs/17/release/vc_redist.x64.exe , install it, then run this again.
  pause
  exit /b 1
)
if "%SRC%"=="" (
  echo Drag the folder with your game packages ^(the one holding 58410A7A and Cache^) into this
  echo window, or type its path, then press Enter.
  set /p "SRC=Folder: "
)
set "SRC=%SRC:"=%"
if not exist "%SRC%\" (
  echo Folder not found: %SRC%
  pause
  exit /b 1
)
echo Building the Android game pack. It takes a while ^(about 15 to 30 minutes^), keep this window open.
"%HERE%tools\hod_builder.exe" --console --content "%SRC%" --work "%HERE%work" --out "%HERE%CastleCoop\pack" --export "%HERE%CastleCoop" --kit "%HERE%kit" --rexglue "%HERE%tools\rexglue.exe"
if errorlevel 1 (
  echo.
  echo The build failed. The logs are in "%HERE%work\logs".
  pause
  exit /b 1
)
echo.
echo Done. Copy the folder
echo   %HERE%CastleCoop
echo to the top of your Android device's internal storage or SD card ^(replace the old one^),
echo then open Castle Coop: it installs the game pack and Start game works.
echo You can delete the "work" folder afterwards to free space.
pause
