#!/bin/zsh
# Builds and flashes the puck over USB-C, then shows its log (Ctrl+] to quit).
#   tools/flash.sh             normal firmware
#   tools/flash.sh --encrypt   settings stored encrypted. PERMANENT: burns a key into the chip.
# Tap BOOT within 5 s of start-up for the board tests. Sign in afterwards with chatgpt_setup.py.
set -e
cd "${0:A:h}/../firmware"
command -v idf.py > /dev/null || { print "Load ESP-IDF v6.0.3 first: source <esp-idf>/export.sh"; exit 1; }
port=${PUCK_PORT:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -1)}
[[ -n $port ]] || { print "No puck on USB (looked for /dev/cu.usbmodem*)."; exit 1; }
if [[ $1 == --encrypt ]]; then
  print "On first start the chip burns an encryption key into itself. This can never be undone."
  print "Everything saved on the puck is erased, so run tools/chatgpt_setup.py again afterwards."
  print "From then on always flash with --encrypt."
  read "ok?Type BURN to go ahead: "
  [[ $ok == BURN ]] || { print "Nothing changed."; exit 1; }
  # Old unencrypted settings must not stay in flash.
  idf.py -B build_secure -D SDKCONFIG=sdkconfig.secure_build \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.secure" -p "$port" build erase-flash flash monitor
else
  idf.py -p "$port" build flash monitor
fi
