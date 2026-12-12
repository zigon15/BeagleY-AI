#!/usr/bin/env bash
set -euo pipefail

# sudo ./flash.py uses the system Python in isolated mode, outside uv.
packages=(python3-questionary python3-tqdm)
if (( EUID == 0 )); then
    exec apt-get install "${packages[@]}"
fi
exec sudo apt-get install "${packages[@]}"
