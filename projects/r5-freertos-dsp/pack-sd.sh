#!/usr/bin/env bash
set -euo pipefail
out=$1
obj=$2
tools=$3
mkdir -p "$out"
work=$(mktemp -d "$out/.pack.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
boot="$work/stage/boot"
mkdir -p "$boot"
install -m 0644 "$obj/sbl/tiboot3.bin" "$obj/app" "$boot/"
image="$work/sd.img"
truncate -s 33M "$image"
printf 'label: dos\nstart=2048, size=65536, type=e, bootable\n' | sfdisk --quiet "$image"
fat="$image@@1048576"
mformat -i "$fat" -T 65536 -H 2048 -v R5DSP ::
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
    (cd "$work" && sha256sum sd.img)
} > "$work/build-info.txt"
exec 9< "$out"
flock 9
if [[ -d "$out/stage" ]]; then mv "$out/stage" "$work/previous"; fi
mv "$work/stage" "$out/stage"
mv "$work/build-info.txt" "$out/build-info.txt"
mv "$image" "$out/sd.img"
