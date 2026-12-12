#!/usr/bin/env bash
set -euo pipefail
ethernet=$1
export PATH="$PATH:$(realpath ../../sdk)/mtools/usr/bin"
tmp=$(mktemp -d "$OUT/.package.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
root="$tmp/work/stage/rootfs"
boot="$tmp/sd/stage/boot"
mkdir -p "$boot"

install_boot_firmware() {
    install -m 0644 "$SPL_R5" "$boot/tiboot3.bin"
    install -m 0644 "$SPL_A53" "$UBOOT" "$boot/"
}

fill_boot_partition() {
    local fat="$1@@1048576" boot_mib=$2 entry
    mformat -i "$fat" -T "$((boot_mib * 2048))" -H 2048 -F -v BOOT ::
    mcopy -i "$fat" "$boot/tiboot3.bin" ::
    shopt -s dotglob
    for entry in "$boot"/*; do
        [[ $entry == "$boot/tiboot3.bin" ]] || mcopy -sm -i "$fat" "$entry" ::
    done
}

# Finish every requested artifact before publishing. The Makefile holds the
# project lock; restore the old set if any rename fails.
rollback() {
    local path
    for path in "${outputs[@]}"; do
        if [[ ! -e "$tmp/$path" ]]; then mv "$OUT/$path" "$tmp/$path"; fi
        if [[ -e "$tmp/old/$path" ]]; then mv "$tmp/old/$path" "$OUT/$path"; fi
    done
    rm -rf -- "$tmp"
}

publish_outputs() {
    local path
    outputs=("$@")
    mkdir -p "$tmp/old/work"
    trap rollback EXIT
    for path in "${outputs[@]}"; do
        if [[ -e "$OUT/$path" ]]; then mv "$OUT/$path" "$tmp/old/$path"; fi
        mv "$tmp/$path" "$OUT/$path"
    done
    trap 'rm -rf -- "$tmp"' EXIT
}

if [[ $1 == netboot-sd ]]; then
    install_boot_firmware
    install -m 0644 src/netboot/uEnv.txt "$boot/"
    # Pair this bootstrap with the host without assuming the board's IP.
    key="$OUT/work/netboot.key"
    token=$(cat "$key")
    [[ $token =~ ^[0-9a-f]{32}$ ]] || { echo "Invalid $key" >&2; exit 1; }
    printf 'netboot_key=%s\n' "$token" >> "$boot/uEnv.txt"
    image="$tmp/sd/sd.img"
    truncate -s 65M "$image"
    printf 'label: dos\nlabel-id: 0xbee16701\nstart=2048, size=131072, type=c, bootable\n' | sfdisk --quiet "$image"
    fill_boot_partition "$image" 64
    state=clean
    if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
    {
        echo "Git: $(git rev-parse HEAD) ($state)"
        echo "Ethernet bootstrap: BeagleY-AI HS-FS; U-Boot 919ec3c + MAIN_UART1; TF-A 2.12; OP-TEE 4.5"
        echo "Processor SDK Linux AM67A: 11.00.00.08"
        "${CROSS_COMPILE}gcc" --version | sed -n '1p'
        (cd "$tmp/sd" && sha256sum sd.img)
    } > "$tmp/sd/build-info.txt"
    mv "$tmp/sd" "$tmp/netboot-sd"
    publish_outputs netboot-sd
    echo "Packaged $OUT/netboot-sd/sd.img (Ethernet bootstrap)"
    exit 0
fi

kernel="$OUT/work/linux"
release=$(cat "$kernel/release")
mkdir -p "$root"

# Drop SDK modules even if their release happens to match. Only the kernel
# and drivers built together by this project belong in its root filesystem.
tar --numeric-owner --exclude='./boot/*' --exclude='./usr/lib/modules/*' -xpf \
    "$SDK/filesystem/tisdk-tiny-image-j722s-evm.rootfs.tar.xz" -C "$root"
root_mode=$(stat -c %a "$root")
mkdir -p "$root/usr/lib/modules"
tar --no-overwrite-dir --numeric-owner -xpf "$kernel/modules.tar" -C "$root/usr/lib/modules"
install -m 0755 "$OBJ/beagley-hello" "$root/usr/bin/beagley-hello"
rsync -a --chown=0:0 --exclude='/.gitkeep' overlay/ "$root/"
chmod "$root_mode" "$root"
if grep -qx 'CONFIG_MODULES=y' "$kernel/config"; then depmod -b "$root" "$release"; fi
tar --numeric-owner -cpf "$tmp/work/rootfs.tar" -C "$root" .

rsync -a --chown=0:0 boot/ "$boot/"
install_boot_firmware
install -m 0644 "$kernel/Image" "$kernel/$DTB" "$boot/"

# Preserve the existing 64/128 MiB partitions for the examples; leave space
# for additional modules or a larger kernel if the project config changes.
read -r boot_used _ < <(du -sm "$boot")
read -r root_used _ < <(du -sm "$root")
boot_mib=$((boot_used + 8))
root_mib=$((root_used + root_used / 4 + 16))
if ((boot_mib < 64)); then boot_mib=64; fi
if ((root_mib < 128)); then root_mib=128; fi
image="$tmp/sd/sd.img"
truncate -s "$((1 + boot_mib + root_mib))M" "$image"
sfdisk --quiet "$image" <<MBR
label: dos
label-id: $PARTITION_ID
start=2048, size=$((boot_mib * 2048)), type=c, bootable
start=$(((1 + boot_mib) * 2048)), size=$((root_mib * 2048)), type=83
MBR
fill_boot_partition "$image" "$boot_mib"
mkfs.ext4 -q -F -b 4096 -L rootfs -E "offset=$(((1 + boot_mib) * 1048576))" \
    -d "$root" "$image" "$((root_mib * 256))"

state=clean
if [[ -n $(git status --porcelain) ]]; then state=dirty; fi
read -r config_digest _ < <(sha256sum "$kernel/config")
{
    echo "Git: $(git rev-parse HEAD) ($state)"
    echo "Processor SDK Linux AM67A: 11.00.00.08"
    echo "Linux: $release"
    echo "Linux config SHA-256: $config_digest"
    "${CROSS_COMPILE}gcc" --version | sed -n '1p'
    if [[ "$PAYLOAD_CC" != "${CROSS_COMPILE}gcc" ]]; then "$PAYLOAD_CC" --version | sed -n '1p'; fi
} > "$tmp/build-info.txt"
cp "$tmp/build-info.txt" "$tmp/sd/build-info.txt"
echo "BeagleY-AI U-Boot: 919ec3c + MAIN_UART1; TF-A 2.12; OP-TEE 4.5" >> "$tmp/sd/build-info.txt"
(cd "$tmp/sd" && sha256sum sd.img >> build-info.txt)

outputs=(work/stage work/rootfs.tar sd)
if [[ $ethernet == 1 ]]; then
    net="$tmp/ethernet"
    mkdir -p "$net/tftp"
    cp "$kernel/Image" "$kernel/$DTB" "$net/tftp/"
    cp --reflink=auto "$tmp/work/rootfs.tar" "$net/"
    cp "$tmp/build-info.txt" "$net/build-info.txt"
    (cd "$net" && sha256sum rootfs.tar tftp/Image "tftp/$DTB" >> build-info.txt)
    outputs+=(ethernet)
fi

publish_outputs "${outputs[@]}"
echo "Packaged $OUT/sd/sd.img (Linux $release)"
