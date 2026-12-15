#!/usr/bin/env bash
# Wakey flasher for macOS and Linux.
#
#   ./flash.sh              interactive menu
#   ./flash.sh --full       full install (firmware + web UI + profiles, resets settings)
#   ./flash.sh --update     firmware only (keeps settings, profiles and logs)
#   ./flash.sh --erase      erase the whole flash
#   ./flash.sh --port /dev/ttyACM0 --full
#
# The board: LilyGO T-2CAN-FD, connected with USB-C.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"

MODE=""
PORT_ARGS=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --full) MODE=full ;;
    --update) MODE=update ;;
    --erase) MODE=erase ;;
    --port|-p) PORT_ARGS=(--port "$2"); shift ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "Unknown option: $1"; exit 2 ;;
  esac
  shift
done

say() { printf '\033[1;33m%s\033[0m\n' "$*"; }
die() { printf '\033[1;31m%s\033[0m\n' "$*"; exit 1; }

# ---------------------------------------------------------------- find esptool
OS="$(uname -s)"; ARCH="$(uname -m)"
case "$OS-$ARCH" in
  Darwin-arm64)            CAND="esptool-macos-arm64/esptool" ;;
  Darwin-x86_64)           CAND="esptool-macos-amd64/esptool" ;;
  Linux-x86_64)            CAND="esptool-linux-amd64/esptool" ;;
  Linux-aarch64|Linux-arm64) CAND="esptool-linux-aarch64/esptool" ;;
  Linux-armv7l|Linux-armv6l) CAND="esptool-linux-armv7/esptool" ;;
  *) CAND="" ;;
esac

ESPTOOL=()
if [[ -n "$CAND" && -f "$DIR/$CAND" ]]; then
  chmod +x "$DIR/$CAND" 2>/dev/null || true
  # macOS: files from a downloaded zip are quarantined; Gatekeeper would block esptool
  [[ "$OS" == "Darwin" ]] && xattr -dr com.apple.quarantine "$DIR" 2>/dev/null || true
  ESPTOOL=("$DIR/$CAND")
elif command -v esptool >/dev/null 2>&1; then
  ESPTOOL=(esptool)
elif command -v esptool.py >/dev/null 2>&1; then
  ESPTOOL=(esptool.py)
elif python3 -c "import esptool" >/dev/null 2>&1; then
  ESPTOOL=(python3 -m esptool)
else
  die "esptool not found. Use the flasher zip for your OS, or install it: python3 -m pip install esptool"
fi

# ---------------------------------------------------------------- images
need() { [[ -f "$DIR/$1" ]] || die "Missing $1 next to this script. Download the complete flasher zip from the Releases page."; }

if [[ -z "$MODE" ]]; then
  echo
  echo "  Wakey flasher – LilyGO T-2CAN-FD"
  echo "  --------------------------------"
  echo "  1) Full install    firmware + web UI + profiles (resets settings, wipes your own profiles and logs)"
  echo "  2) Update          firmware only (keeps settings, profiles and logs)"
  echo "  3) Erase           wipe the whole flash"
  echo
  read -r -p "  Choose 1, 2 or 3 [1]: " choice
  case "${choice:-1}" in
    1) MODE=full ;; 2) MODE=update ;; 3) MODE=erase ;; *) die "Invalid choice" ;;
  esac
fi

echo
say "Connect the T-2CAN-FD with USB-C. If it is not found: hold BOOT, tap RST, release BOOT, and run this again."
echo

run() {
  echo "+ ${ESPTOOL[*]} $*"
  if ! "${ESPTOOL[@]}" --chip esp32s3 "${PORT_ARGS[@]+"${PORT_ARGS[@]}"}" "$@"; then
    echo
    if [[ "$OS" == "Linux" ]]; then
      say "Tip: 'Permission denied' on /dev/ttyACM0? Run: sudo usermod -aG dialout \$USER  (then log out and in)"
    fi
    die "Flashing failed. Try another USB cable/port, or put the board in download mode (hold BOOT, tap RST)."
  fi
}

case "$MODE" in
  full)
    need wakey-factory.bin
    run --baud 921600 write-flash 0x0 wakey-factory.bin
    ;;
  update)
    need wakey-bootloader.bin; need wakey-firmware.bin; need boot_app0.bin
    # bootloader too (fixes boards flashed with the 0.1.0 QIO bootloader);
    # boot_app0 resets the OTA selector so the board boots the freshly written app0
    run --baud 921600 write-flash 0x0 wakey-bootloader.bin 0xe000 boot_app0.bin 0x10000 wakey-firmware.bin
    ;;
  erase)
    run erase-flash
    ;;
esac

echo
say "Done. Press RST on the board (or re-plug USB)."
[[ "$MODE" == "full" ]] && echo "Then join Wi-Fi 'Wakey-XXXX' (password: wakeybench) and open http://192.168.4.1"
exit 0
