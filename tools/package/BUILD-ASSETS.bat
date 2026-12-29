@echo off
setlocal
cd /d "%~dp0"
if not exist "%~dp0starfox_asset_builder.exe" (
  echo The asset builder is missing from this package. Extract the complete ZIP again.
  pause
  exit /b 2
)
if "%~1"=="" (
  echo Drag your own supported, unmodified Star Fox, Starwing, or Star Fox 2 ROM onto BUILD-ASSETS.bat.
  echo Choose the game below to create its asset file. No ROM is included.
  pause
  exit /b 2
)
echo 1. Star Fox / Starwing - Original and EX
echo 2. Star Fox 2
choice /C 12 /N /M "Which game's assets should be built? [1/2] "
if errorlevel 2 (
  "%~dp0starfox_asset_builder.exe" --starfox2 "%~1" "%~dp0Starfox2-Assets.BIN"
) else (
  "%~dp0starfox_asset_builder.exe" "%~1" "%~dp0Starfox-Assets.BIN"
)
set "SFE_ASSET_BUILD_EXIT_CODE=%ERRORLEVEL%"
if not "%SFE_ASSET_BUILD_EXIT_CODE%"=="0" (
  echo Asset creation failed with exit code %SFE_ASSET_BUILD_EXIT_CODE%.
  echo Check the message above and verify your ROM dump.
  pause
  exit /b %SFE_ASSET_BUILD_EXIT_CODE%
)
echo Assets are ready beside this script.
echo Select Star Fox 2 in the desktop game's experience menu to play SF2.
pause
exit /b 0
