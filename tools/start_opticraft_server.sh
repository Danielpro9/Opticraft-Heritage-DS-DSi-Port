#!/bin/sh
# OptiCraft test server (Minecraft 1.2.5). Extra options go to the script (--radius 2, --survival ...).
cd "$(dirname "$0")"
exec python3 opticraft_server.py --world mundo.json "$@"
