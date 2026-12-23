#!/usr/bin/env bash
set -euo pipefail
export PATH="$PATH:$(realpath ../../sdk)/mtools/usr/bin"
# Give unchanged staging trees the same on-disk identity on every repack.
export LC_ALL=C TZ=UTC SOURCE_DATE_EPOCH=1735689600
tmp=$(mktemp -d "$OUT/.package.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
root="$tmp/work/stage/rootfs"
boot="$tmp/sd/stage/boot"
mkdir -p "$boot"

install_boot_firmware() {
    install -m 0644 "$SPL_R5" "$boot/tiboot3.bin"
    install -m 0644 "$SPL_A53" "$UBOOT" "$boot/"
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

rsync -a --chown=0:0 boot/ "$boot/"
install_boot_firmware
install -m 0644 "$kernel/Image" "$kernel/$DTB" "$boot/"

# Size the compact ext4 seed from this build's root.
read -r root_used _ < <(du -sm "$root")
root_mib=$((root_used + root_used / 4 + 16))
if ((root_mib < 128)); then root_mib=128; fi
image="$tmp/sd/sd.img"
python3 -B ../netboot/partitions.py "$image" --disk-id "$PARTITION_ID" \
    --p1 "$boot" --p2 "$root" --root-mib "$root_mib"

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
    echo "BeagleY-AI U-Boot: 919ec3c + MAIN_UART0; TF-A 2.12; OP-TEE 4.5"
    (cd "$tmp/sd" && sha256sum sd.img)
} > "$tmp/sd/build-info.txt"

publish_outputs work/stage sd
echo "Packaged $OUT/sd/sd.img (Linux $release)"
