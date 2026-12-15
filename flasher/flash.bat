@echo off
rem Wakey flasher for Windows 10/11.
rem   flash.bat            interactive menu
rem   flash.bat full       full install (firmware + web UI + profiles, resets settings)
rem   flash.bat update     firmware only (keeps settings, profiles and logs)
rem   flash.bat erase      erase the whole flash
rem   flash.bat full COM5  use a specific port
setlocal
cd /d "%~dp0"

set "ESPTOOL=%~dp0esptool-windows-amd64\esptool.exe"
if not exist "%ESPTOOL%" (
  where esptool >nul 2>nul && (set "ESPTOOL=esptool") || (
    echo esptool.exe not found. Use the complete wakey-flasher-windows.zip from the Releases page.
    goto :fail
  )
)

set "MODE=%~1"
set "PORTARG="
if not "%~2"=="" set "PORTARG=--port %~2"

if "%MODE%"=="" (
  echo.
  echo   Wakey flasher - LilyGO T-2CAN-FD
  echo   --------------------------------
  echo   1^) Full install   firmware + web UI + profiles ^(resets settings, wipes own profiles and logs^)
  echo   2^) Update         firmware only ^(keeps settings, profiles and logs^)
  echo   3^) Erase          wipe the whole flash
  echo.
  choice /c 123 /n /m "  Choose 1, 2 or 3: "
  if errorlevel 3 (set "MODE=erase") else if errorlevel 2 (set "MODE=update") else (set "MODE=full")
)

echo.
echo Connect the T-2CAN-FD with USB-C. If it is not found: hold BOOT, tap RST, release BOOT, and run this again.
echo.

if /i "%MODE%"=="full" (
  if not exist wakey-factory.bin (echo Missing wakey-factory.bin & goto :fail)
  "%ESPTOOL%" --chip esp32s3 %PORTARG% --baud 921600 write-flash 0x0 wakey-factory.bin || goto :fail
) else if /i "%MODE%"=="update" (
  if not exist wakey-firmware.bin (echo Missing wakey-firmware.bin & goto :fail)
  if not exist boot_app0.bin (echo Missing boot_app0.bin & goto :fail)
  if not exist wakey-bootloader.bin (echo Missing wakey-bootloader.bin & goto :fail)
  "%ESPTOOL%" --chip esp32s3 %PORTARG% --baud 921600 write-flash 0x0 wakey-bootloader.bin 0xe000 boot_app0.bin 0x10000 wakey-firmware.bin || goto :fail
) else if /i "%MODE%"=="erase" (
  "%ESPTOOL%" --chip esp32s3 %PORTARG% erase-flash || goto :fail
) else (
  echo Unknown mode "%MODE%". Use full, update or erase.
  goto :fail
)

echo.
echo Done. Press RST on the board ^(or re-plug USB^).
if /i "%MODE%"=="full" echo Then join Wi-Fi "Wakey-XXXX" ^(password: wakeybench^) and open http://192.168.4.1
echo.
pause
exit /b 0

:fail
echo.
echo Flashing failed. Try another USB cable or port, or put the board in download mode ^(hold BOOT, tap RST^).
echo.
pause
exit /b 1
