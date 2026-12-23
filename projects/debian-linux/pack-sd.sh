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

install_wifi_firmware() {
    # Pair the CC33xx driver with TI's firmware and signed regulatory database.
    tar -xJf "$SDK/filesystem/tisdk-edgeai-image-j722s-evm.rootfs.tar.xz" \
        --occurrence=1 --numeric-owner -C "$root" \
        ./usr/lib/firmware/regulatory.db{,.p7s} \
        ./usr/lib/firmware/ti-connectivity/cc33xx{_2nd_loader,_fw,-conf}.bin
    install -Dm644 "$SDK/licenses/aarch64/cc33xx-fw/LICENCE" "$root/usr/share/doc/cc33xx-fw/copyright"
    install -Dm644 "$SDK/licenses/allarch/wireless-regdb/LICENSE" "$root/usr/share/doc/wireless-regdb/copyright"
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

python -B src/rootfs.py "$root"
install_wifi_firmware
root_mode=$(stat -c %a "$root")
mkdir -p "$root/usr/lib/modules"
tar --no-overwrite-dir --numeric-owner -xpf "$kernel/modules.tar" -C "$root/usr/lib/modules"
rsync -a --chown=0:0 --chmod=D755,F644 overlay/ "$root/"
chmod "$root_mode" "$root"
if grep -qx 'CONFIG_MODULES=y' "$kernel/config"; then depmod -b "$root" "$release"; fi

rsync -a --chown=0:0 boot/ "$boot/"
install_boot_firmware
install -m 0644 "$kernel/Image" "$kernel/$DTB" "$boot/"

# Keep room for the journal and package updates before the first growfs.
read -r root_used _ < <(du -sm "$root")
root_mib=$(((root_used + root_used / 6 + 255) / 256 * 256))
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
    echo "Debian IoT source: ${DEBIAN##*/}"
    echo "BeagleY-AI U-Boot: 919ec3c + MAIN_UART0; TF-A 2.12; OP-TEE 4.5"
    (cd "$tmp/sd" && sha256sum sd.img)
} > "$tmp/sd/build-info.txt"

publish_outputs work/stage sd
echo "Packaged $OUT/sd/sd.img (Linux $release)"
