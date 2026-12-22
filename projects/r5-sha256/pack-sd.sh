#!/usr/bin/env bash
set -euo pipefail
out=$1
obj=$2
arm=$3
work=$(mktemp -d "$out/.pack.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
sd="$work/sd"
boot="$sd/stage/boot"
mkdir -p "$boot"
install -m 0644 "$obj/tiboot3.bin" "$boot/"
export TZ=UTC SOURCE_DATE_EPOCH=946684800
image="$sd/sd.img"
truncate -s 33M "$image"
printf 'label: dos\nlabel-id: 0xbee10004\nstart=2048, size=65536, type=e, bootable\n' | sfdisk --quiet "$image"
fat="$image@@1048576"
mformat -i "$fat" -T 65536 -H 2048 -N 0xbee10004 -v R5SHA256 ::
mcopy -i "$fat" "$boot/tiboot3.bin" ::
mcopy -i "$fat" ::tiboot3.bin - | cmp "$boot/tiboot3.bin" -
state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
{
    echo "Git: $(git rev-parse HEAD) ($state)"
    echo "Processor SDK RTOS J722S: 11.02.00.10; MCU+ SDK: 11.02.00.18"
    "$arm/bin/tiarmclang" --version | sed -n '1p'
    echo "SysConfig: 1.26.2.4477"
    echo "Netboot payload: tiboot3.bin only"
    (cd "$sd" && sha256sum sd.img stage/boot/tiboot3.bin)
} > "$sd/build-info.txt"
if [[ -d "$out/sd" ]]; then mv "$out/sd" "$work/old"; fi
if ! mv "$sd" "$out/sd"; then
    if [[ -d "$work/old" ]]; then mv "$work/old" "$out/sd"; fi
    exit 1
fi
