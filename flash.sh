#!/usr/bin/env bash
# Flash SmartBrew firmware (and optionally the LittleFS dashboard) with port selection.
# Usage: ./flash.sh [-p PORT] [-e ENV] [-f] [-m] [-h]
#   -p PORT  serial port (skips the menu)
#   -e ENV   PlatformIO environment (default: esp32)
#   -f       also upload the filesystem image (data/ -> LittleFS)
#   -m       open the serial monitor afterwards
set -euo pipefail
cd "$(dirname "$0")"

ENV_NAME="esp32"; PORT=""; UPLOAD_FS=0; MONITOR=0
while getopts "p:e:fmh" opt; do
  case "$opt" in
    p) PORT="$OPTARG" ;;
    e) ENV_NAME="$OPTARG" ;;
    f) UPLOAD_FS=1 ;;
    m) MONITOR=1 ;;
    h|*) sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  esac
done

command -v pio >/dev/null 2>&1 || { echo "error: PlatformIO (pio) not found in PATH" >&2; exit 1; }

if [[ -z "$PORT" ]]; then
  ports=()
  while IFS= read -r p; do [[ -n "$p" ]] && ports+=("$p"); done < <(
    ls /dev/cu.usbserial* /dev/cu.usbmodem* /dev/cu.SLAB_USBtoUART* /dev/cu.wchusbserial* \
       /dev/ttyUSB* /dev/ttyACM* 2>/dev/null || true)
  if [[ ${#ports[@]} -eq 0 ]]; then
    echo "error: no serial ports found. Connect the board or pass -p PORT." >&2; exit 1
  elif [[ ${#ports[@]} -eq 1 ]]; then
    PORT="${ports[0]}"; echo "Using port: $PORT"
  else
    echo "Select a serial port:"
    PS3="Port number: "
    select PORT in "${ports[@]}"; do
      [[ -n "${PORT:-}" ]] && break
      echo "Invalid choice."
    done
  fi
fi
[[ -e "$PORT" ]] || { echo "error: $PORT does not exist" >&2; exit 1; }

echo "==> Flashing firmware ($ENV_NAME) to $PORT"
pio run -e "$ENV_NAME" -t upload --upload-port "$PORT"

if [[ $UPLOAD_FS -eq 1 ]]; then
  echo "==> Uploading filesystem image"
  pio run -e "$ENV_NAME" -t uploadfs --upload-port "$PORT"
fi

if [[ $MONITOR -eq 1 ]]; then
  pio device monitor -e "$ENV_NAME" --port "$PORT"
fi
