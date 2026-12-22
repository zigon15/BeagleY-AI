#!/usr/bin/env bash
set -euo pipefail
# Make passes its jobserver to this script as a recursive recipe. Such
# recipes still execute under -n/-q/-t; don't publish a cache in those modes.
makeflags=${MAKEFLAGS:-}
case "${makeflags%% *}" in
    -*|*=*) ;; # Long option or command-line variable, not single-letter flags.
    *[nqt]*) exit 0 ;;
esac
umask 022
make=$1
skip=$2
work="$OUT/work"
obj="$OBJ/linux"
cache="$work/linux"
board=../../src/linux
tmp=$(mktemp -d "$work/.linux.XXXXXX")
cleanup() {
    if [[ -d "$tmp/previous" && ! -d "$cache" ]]; then mv "$tmp/previous" "$cache"; fi
    rm -rf -- "$tmp"
}
trap cleanup EXIT
new="$tmp/kernel"
mkdir "$new"

# The distributed SDK source is a Git checkout with TI changes on top of HEAD.
# Include those changes in the identity without writing to its shared index.
export GIT_OPTIONAL_LOCKS=0
(
    echo "SDK: $(basename "$SDK")"
    sha256sum build-linux.sh src/linux/defconfig src/linux/peripherals.dtsi "$board/console.dtsi" \
        "$board/tps65219-irq.patch" "$board/unused-serdes.dtsi"
    "${CROSS_COMPILE}gcc" --version | sed -n '1p'
    cd "$KERNEL"
    git rev-parse HEAD
    git diff --no-ext-diff --binary HEAD | sha256sum
    git ls-files --others --exclude-standard -z | xargs -0 -r sha256sum | sha256sum
) > "$new/inputs"

artifacts=(inputs config release Image "$DTB" modules.tar)
if [[ $skip == 1 ]]; then
    if cmp -s "$new/inputs" "$cache/inputs" &&
        (cd "$cache" && sha256sum "${artifacts[@]}" | cmp -s SHA256SUMS -); then
        echo "Reusing Linux $(cat "$cache/release")"
        exit 0
    fi
    echo "Missing, incomplete or stale project kernel. Run ./projects/${PWD##*/}/build.py sd first." >&2
    exit 1
fi

kbuild=("$make" -C "$KERNEL" "O=$obj" ARCH=arm64 "CROSS_COMPILE=$CROSS_COMPILE" LOCALVERSION=)
# Use Kconfig to expand this project's savedefconfig. It preserves .config's
# mtime if the result is unchanged, allowing Kbuild to reuse existing objects.
config=$(realpath --relative-to="$KERNEL/arch/arm64/configs" src/linux/defconfig)
"${kbuild[@]}" "KBUILD_DEFCONFIG=$config" defconfig
# Out-of-tree Kbuild searches the object tree before the SDK via VPATH.
# Stage only the patched driver and preserve its mtime on incremental builds.
driver=drivers/regulator/tps65219-regulator
patch -s --batch --forward --fuzz=0 -r - -o "$tmp/regulator.c" "$KERNEL/$driver.c" \
    < "$board/tps65219-irq.patch"
if ! cmp -s "$tmp/regulator.c" "$obj/$driver.c"; then
    mkdir -p "$obj/drivers/regulator"
    mv "$tmp/regulator.c" "$obj/$driver.c"
fi
targets=(Image)
if grep -qx 'CONFIG_MODULES=y' "$obj/.config"; then targets+=(modules); fi
"${kbuild[@]}" "${targets[@]}"
if grep -q '^CONFIG_REGULATOR_TPS65219=[ym]$' "$obj/.config" &&
    ! grep -Fxq "source_$driver.o := $driver.c" "$obj/drivers/regulator/.tps65219-regulator.o.cmd"; then
    echo "Kbuild did not use the patched TPS65219 driver" >&2
    exit 1
fi
release=$(cat "$obj/include/config/kernel.release")
modules="$tmp/install/lib/modules"
mkdir -p "$modules"
if grep -qx 'CONFIG_MODULES=y' "$obj/.config"; then
    "${kbuild[@]}" modules_install "INSTALL_MOD_PATH=$tmp/install" INSTALL_MOD_STRIP=1 DEPMOD=true
    rm -f -- "$modules/$release/build" "$modules/$release/source"
fi
tar --numeric-owner --owner=0 --group=0 -cf "$new/modules.tar" -C "$modules" .
install -m 0644 "$obj/arch/arm64/boot/Image" "$new/"
# Compile the SDK board tree with the same console description used by SPL
# and U-Boot. Keep the SDK source untouched.
printf '#include "%s"\n' "${DTB%.dtb}.dts" console.dtsi unused-serdes.dtsi peripherals.dtsi |
    cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I src/linux -I "$board" \
        -I "$KERNEL/arch/arm64/boot/dts/ti" -I "$KERNEL/include" - |
    dtc -q -I dts -O dtb -o "$new/$DTB"
cp "$obj/.config" "$new/config"
echo "$release" > "$new/release"
(cd "$new" && sha256sum "${artifacts[@]}" > SHA256SUMS)
if [[ -d "$cache" ]]; then mv "$cache" "$tmp/previous"; fi
mv "$new" "$cache"
