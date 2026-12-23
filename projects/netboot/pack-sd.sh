#!/usr/bin/env bash
set -euo pipefail
out=$1
obj=$2
arm=$3
source layout.env
mkdir -p "$out"
work=$(mktemp -d "$out/.pack.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
boot="$work/stage/boot"
mkdir -p "$boot" "$work/stage/raw"
install -m 0644 "$obj/a/tiboot3.bin" "$boot/"
install -m 0644 "$obj/b/tiboot3.bin" "$work/stage/raw/"
image="$work/sd.img"
info="$work/build-info.txt"
state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
{
    echo "Git: $(git rev-parse HEAD) ($state)"
    echo "Processor SDK RTOS J722S: 11.02.00.10; MCU+ SDK: 11.02.00.18"
    "$arm/bin/tiarmclang" --version | sed -n '1p'
    echo "SysConfig: 1.26.2.4477"
} > "$info"

publish() {
    (cd "$work" && sha256sum *.img >> build-info.txt)
    if [[ -d "$out/stage" ]]; then mv "$out/stage" "$work/previous"; fi
    mv "$work/stage" "$out/stage"
    mv "$info" "$work"/*.img "$out/"
}

# List entries in MBR order, not physical order. P3 is the only active FAT.
first="$image@@$((PROJECT_LBA * 512))"
third="$image@@$((FAT_LBA * 512))"
format_card() {
    local disk_id=$1
    truncate -s "$((END_LBA * 512))" "$image"
    sfdisk --quiet "$image" <<MBR
label: dos
label-id: $disk_id
start=$PROJECT_LBA, size=$((ROOT_LBA - PROJECT_LBA)), type=c
start=$ROOT_LBA, size=$((END_LBA - ROOT_LBA)), type=83
start=$FAT_LBA, size=$((PROJECT_LBA - FAT_LBA)), type=e, bootable
MBR
    mformat -i "$first" -F -T "$((ROOT_LBA - PROJECT_LBA))" -H "$PROJECT_LBA" -v PROJECT ::
    mkfs.ext4 -q -F -b 4096 -E "offset=$((ROOT_LBA * 512))" -L rootfs "$image" "$(((END_LBA - ROOT_LBA) / 8))"
    mformat -i "$third" -T "$((PROJECT_LBA - FAT_LBA))" -H "$FAT_LBA" -v NETBOOT ::
    mcopy -i "$third" "$boot/tiboot3.bin" ::
    mcopy -i "$third" ::tiboot3.bin - | cmp "$boot/tiboot3.bin" -
}

pack_phase1() {
    local b="$work/stage/raw/tiboot3.bin" c="$work/stage/p1/tiboot3.bin"
    install -Dm 0644 "$obj/c/tiboot3.bin" "$c"
    format_card 0xbee1f101
    # The ROM tries LBA 0 first, then falls back to B at 4 MiB.
    dd if="$b" of="$image" bs=512 seek="$RAW_LBA" conv=notrunc status=none
    cp --sparse=always "$image" "$work/empty.img"
    mcopy -i "$first" "$c" ::

    # Positive control: both signed files are present; swap only the two flags.
    cp --sparse=always "$image" "$work/p1.img"
    sfdisk --quiet --activate "$work/p1.img" 1
    # Simulate an interrupted format, including loss of the backup FAT32 BPB.
    cp --sparse=always "$image" "$work/damaged.img"
    dd if=/dev/zero of="$work/damaged.img" bs=512 seek="$PROJECT_LBA" count=32 conv=notrunc status=none

    mcopy -i "$first" ::tiboot3.bin - | cmp "$c" -
    cmp -n "$(stat -c %s "$b")" "$b" "$image" 0 "$((RAW_LBA * 512))"
    {
        echo "Phase 1 ROM probe: P3 A ($FAT_LBA), raw B ($RAW_LBA), P1 C ($PROJECT_LBA); rootfs ($ROOT_LBA)"
        echo "Expected cold boot: sd.img A, p1.img C, empty.img A, damaged.img A"
    } >> "$info"
}

if [[ ${4:-} == phase1 ]]; then
    pack_phase1
    publish
    echo "Phase 1: sudo ./flash.py --phase1 p3, then ./uart.sh and power on."
    echo "Expect A -> b -> B -> r -> B -> power cycle -> A. Controls: p1 -> C, empty -> A, damaged -> A."
    exit 0
fi

install -Dm 0644 "$obj/c/tiboot3.bin" "$work/stage/local/tiboot3.bin"
format_card "$DISK_ID"
python3 -B deploy.py provision "$image" "$work/stage/raw/tiboot3.bin" "$work/stage/local/tiboot3.bin"
{
    echo "Netboot layout: $DISK_ID"
    echo "Netboot sizing: P2 at card end"
    echo "Netboot protocol: 4"
    echo "Boot Manager manifests: 4 (legacy), 6 (project layouts)"
    echo "BeagleY-AI HS-FS WKUP R5F V2 template: P1 project $PROJECT_LBA, P2 rootfs $ROOT_LBA, P3 updater $FAT_LBA (active)"
    echo "LBAs: raw $RAW_LBA, recovery $LOCAL_LBA, metadata $META0 and $META1"
} >> "$info"
for dir in "$work/stage/raw" "$work/stage/local"; do
    cp "$info" "$dir/"
    (cd "$dir" && sha256sum tiboot3.bin >> build-info.txt)
done
publish
echo "Packaged netboot v4/v6: $out/sd.img (fixed P3 at LBA $FAT_LBA)"
echo "Boot Manager UART 1000000 8N1: Enter boots the installed project; 'l' installs Recovery Firmware."
echo "./netboot.py netboot serves Test Firmware on $SERVER:$PORT/udp."
