#!/bin/bash
# Double-click on macOS. Opens Terminal and runs the flasher.
cd "$(dirname "$0")" && bash ./flash.sh "$@"
echo; read -r -p "Press Enter to close..." _
