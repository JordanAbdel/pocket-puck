#!/bin/zsh
# Double-click on a Mac, with the puck plugged in. Keeps its one Python package in its own folder.
cd "${0:A:h}"
venv="$HOME/Library/Application Support/PocketPuck/venv"
if [[ ! -x $venv/bin/python ]] || ! "$venv/bin/python" -c 'import serial' 2>/dev/null; then
  print "Getting ready (first time only)..."
  python3 -m venv "$venv" && "$venv/bin/python" -m pip -q install pyserial || { print "Could not get ready. Is this Mac online?"; read -k1; exit 1; }
fi
"$venv/bin/python" chatgpt_setup.py "$@"
print "\nPress any key to close."
read -k1
