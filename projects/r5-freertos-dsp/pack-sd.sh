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
if (( $(stat -c %s "$boot/app") > 4 * 1024 * 1024 )); then
    echo "Signed app exceeds the SBL's 4 MiB image buffer" >&2
    exit 1
fi

# Repack on every build, keeping the MBR and FAT metadata reproducible.
export TZ=UTC SOURCE_DATE_EPOCH=946684800
image="$sd/sd.img"
truncate -s 33M "$image"
printf 'label: dos\nlabel-id: 0xbee10003\nstart=2048, size=65536, type=e, bootable\n' | sfdisk --quiet "$image"
fat="$image@@1048576"
mformat -i "$fat" -T 65536 -H 2048 -N 0xbee10003 -v R5DSP ::
mcopy -i "$fat" "$boot/tiboot3.bin" "$boot/app" ::

revision=$(git rev-parse HEAD)
state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
{
    echo "Git: $revision ($state)"
    echo "Processor SDK RTOS J722S: 11.02.00.10; MCU+ SDK: 11.02.00.18"
    "$tools/ti-cgt-armllvm_4.0.4.LTS/bin/tiarmclang" --version | sed -n '1p'
    printf 'C7000 CGT: '
    "$tools/ti-cgt-c7000_5.0.0.LTS/bin/cl7x" --compiler_revision
    echo "SysConfig: 1.26.2.4477"
    (cd "$sd" && sha256sum sd.img)
} > "$sd/build-info.txt"

if [[ -d "$out/sd" ]]; then mv "$out/sd" "$work/old"; fi
if ! mv "$sd" "$out/sd"; then
    if [[ -d "$work/old" ]]; then mv "$work/old" "$out/sd"; fi
    exit 1
fi
echo "Packaged $out/sd/sd.img"
