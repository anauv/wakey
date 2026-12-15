Wakey flasher – LilyGO T-2CAN-FD
================================

1. Connect the T-2CAN-FD to your computer with a USB-C data cable.
2. Start the flasher:
     Windows : double-click  flash.bat
     macOS   : double-click  flash.command
               (if macOS blocks it: right-click > Open, or in Terminal:  bash flash.sh)
     Linux   : ./flash.sh    (serial access: sudo usermod -aG dialout $USER, then log in again)
3. Choose:
     1  Full install  - first time, or to reset everything (wipes settings + own profiles)
     2  Update        - new firmware, keeps settings, profiles and logs
     3  Erase         - wipe the flash
4. Press RST on the board. Join Wi-Fi "Wakey-XXXX" (password: wakeybench)
   and open http://192.168.4.1

Board not found?  Hold BOOT, tap RST, release BOOT, then run the flasher again.
Choose the port yourself:  flash.bat full COM5   /   ./flash.sh --port /dev/ttyACM0 --full

No install at all: use the web flasher in Chrome or Edge (link in the project README).

Includes esptool by Espressif Systems (GPL-2.0), unmodified: https://github.com/espressif/esptool
Wakey: https://github.com/anauv/wakey  (MIT)
