#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"

deps=$(cd ../../sdk && pwd)
sdk="$deps/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08"
cc=$1
export PATH="$PATH:$deps/mtools/usr/bin"
dtb=k3-am67a-beagley-ai.dtb

out="$PWD/../../build/r5-hello"
mkdir -p "$out"
work=$(mktemp -d "$out/.stage.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
root="$work/stage/rootfs"
boot="$work/stage/boot"
mkdir -p "$root" "$boot"

tar --numeric-owner --exclude='./boot/*' -xpf "$sdk/filesystem/tisdk-tiny-image-j722s-evm.rootfs.tar.xz" -C "$root"
install -D -m 0644 "$out/obj/mcu-r5.elf" "$root/usr/lib/firmware/j722s-mcu-r5f0_0-fw"
# The tiny rootfs omits these loadable drivers. Use modules from the same SDK kernel.
modules=("$root"/usr/lib/modules/*)
release=${modules[0]##*/}
drivers="./usr/lib/modules/$release/kernel/drivers"
tar --numeric-owner -xpf "$sdk/filesystem/tisdk-edgeai-image-j722s-evm.rootfs.tar.xz" \
    -C "$root" "$drivers/mailbox/omap-mailbox.ko" "$drivers/remoteproc/ti_k3_r5_remoteproc.ko"
rsync -a --chown=0:0 --exclude='/.gitkeep' overlay/ "$root/"
depmod -b "$root" "$release"

install -m 0644 "$deps/beagley-boot/"{tiboot3.bin,tispl.bin,u-boot.img} "$out/obj/devicetree/$dtb" "$boot/"
install -m 0644 "$sdk/board-support/prebuilt-images/Image-j722s-evm.bin" "$boot/Image"
rsync -a --chown=0:0 boot/ "$boot/"
touch "$root" "$boot"

# MBR: 1 MiB alignment, 64 MiB bootable FAT32, 128 MiB ext4.
image="$work/sd.img"
truncate -s 193M "$image"
sfdisk --quiet "$image" <<'MBR'
label: dos
label-id: 0xbee10002
start=2048, size=131072, type=c, bootable
start=133120, size=262144, type=83
MBR
fat="$image@@1048576"
mformat -i "$fat" -T 131072 -H 2048 -F -v BOOT ::
mcopy -i "$fat" "$boot/tiboot3.bin" ::
shopt -s dotglob
for entry in "$boot"/*; do
    [[ $entry == "$boot/tiboot3.bin" ]] || mcopy -sm -i "$fat" "$entry" ::
done
mkfs.ext4 -q -F -b 4096 -L rootfs -E offset=68157440 -d "$root" "$image" 32768

revision=$(git rev-parse HEAD)
state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
{
    echo "Git: $revision ($state)"
    echo "Processor SDK Linux AM67A: 11.00.00.08"
    echo "BeagleY-AI U-Boot: v2025.07-Beagle-11.01.05"
    "$cc" --version | sed -n '1p'
    (cd "$work" && sha256sum sd.img)
} > "$work/build-info.txt"
exec 9< "$out"
flock 9
if [[ -d "$out/stage" ]]; then mv "$out/stage" "$work/previous"; fi
mv "$work/stage" "$out/stage"
mv "$work/build-info.txt" "$out/build-info.txt"
mv "$image" "$out/sd.img"
echo "Built build/r5-hello/sd.img"
