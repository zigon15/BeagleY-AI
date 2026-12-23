#!/usr/bin/env bash
set -euo pipefail
out=$1
obj=$2
tools=$3
mkdir -p "$out"
work=$(mktemp -d "$out/.pack.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
sd="$work/sd"
boot="$sd/stage/boot"
mkdir -p "$boot"
install -m 0644 "$obj/sbl/tiboot3.bin" "$obj/app" "$boot/"
if (( $(stat -c %s "$boot/app") > 16 * 1024 * 1024 )); then
    echo "Signed app exceeds the SBL's 16 MiB image buffer" >&2
    exit 1
fi

# Repack on every build, keeping the MBR and FAT metadata reproducible.
export TZ=UTC SOURCE_DATE_EPOCH=946684800
image="$sd/sd.img"
python3 -B ../netboot/partitions.py "$image" --disk-id 0xbee10013 --p1 "$boot"

revision=$(git rev-parse HEAD)
state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
{
    echo "Git: $revision ($state)"
    echo "Project layout: P1 boot FAT32"
    echo "Processor SDK RTOS J722S: 11.02.00.10; MCU+ SDK: 11.02.00.18"
    "$tools/ti-cgt-armllvm_4.0.4.LTS/bin/tiarmclang" --version | sed -n '1p'
    echo "TI C7000 5.0.0.LTS; TIDL 11.02.12.00; SS-8610"
    echo "SysConfig: 1.26.2.4477"
    (cd "$sd" && sha256sum sd.img)
} > "$sd/build-info.txt"

if [[ -d "$out/sd" ]]; then mv "$out/sd" "$work/old"; fi
if ! mv "$sd" "$out/sd"; then
    if [[ -d "$work/old" ]]; then mv "$work/old" "$out/sd"; fi
    exit 1
fi
echo "Packaged $out/sd/sd.img"
