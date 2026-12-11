# BeagleY-AI examples

On a Linux x86-64 host, run `./setup.py` and choose the inputs for your project:

- **Linux examples:** select **Extract and install the SDK locally** and **Prepare BeagleY-AI boot files and SD tools**. These builds use Bash, `fakeroot`, GNU tar with `xz`, `rsync`, `cpp`, `dtc`, `sfdisk`, `mkfs.ext4` and mtools; `r5-hello` also uses `depmod`.
- **Standalone RTOS example:** select **Prepare standalone R5 FreeRTOS and DSP SDK**. This uses the J722S RTOS SDK, TI Arm and C7000 compilers, and SysConfig. The host also needs GNU Make, Bash, Python 3, OpenSSL and `sfdisk`. Setup provides mtools locally via `dpkg-deb` if needed.

`build.sh` invokes each project's own Makefile (GNU Make 4.3 or newer) and accepts options such as `-j4`. `clean.sh` removes only that project's outputs. Building needs neither root nor an SD card.

Edit code in `projects/<project>/src/`. For Linux projects, `overlay/` mirrors the target root and `boot/` mirrors the FAT partition. For example, `overlay/etc/example.conf` becomes `/etc/example.conf`. Overlay files take precedence over files installed earlier; use the canonical `usr/bin/` and `usr/lib/` paths on the merged-`/usr` rootfs.

Inspect `build/<project>/stage/boot/` and (for Linux) `stage/rootfs/` to see what was packaged. Staging is regenerated on repackaging. `obj/` holds the unstripped programs, device-tree intermediates or per-core linker maps and generated configuration. `build-info.txt` records build versions and the checksum of `sd.img`. Linux images are assembled under `fakeroot`, so on-disk file ownership can differ from what your host displays in the staging tree.

| Build command (from repository root) | SD image | On the board |
| --- | --- | --- |
| `./projects/base-linux/build.sh` | `build/base-linux/sd.img` | Run `beagley-hello` at the Linux prompt to print the hostname, kernel and CPU architecture. |
| `./projects/r5-hello/build.sh` | `build/r5-hello/sd.img` | The MCU R5F0_0 firmware writes a greeting to its remoteproc trace, then waits for interrupts. Linux still runs on the A53 cores. |
| `./projects/r5-freertos-dsp/build.sh` | `build/r5-freertos-dsp/sd.img` | FreeRTOS on MCU R5F requests a sum from C75SS0 via DDR and reports it on the debug UART (115200 8N1). No A53 boot. |

The two Linux projects create their own partition table, build the BeagleY-AI device tree, and install [BeagleBoard's boot firmware](https://github.com/beagleboard/u-boot-beagley-ai/releases/tag/v2025.07-Beagle-11.01.05), the SDK kernel, and its tiny Linux userspace. Each image is 193 MiB. `r5-hello` adds the Linux mailbox and remoteproc drivers and installs its firmware at `/lib/firmware/j722s-mcu-r5f0_0-fw`. To read its greeting as root on the board:

```sh
for core in /sys/class/remoteproc/remoteproc*; do
    if [ "$(cat "$core/name")" = "79000000.r5f" ]; then
        cat "/sys/kernel/debug/remoteproc/${core##*/}/trace0"
    fi
done
```

The standalone project targets a stock **HS-FS** BeagleY-AI. Its FAT boot partition contains `tiboot3.bin` (WKUP R5 SD bootloader with TI system firmware and BeagleY-AI LPDDR4 configuration) and `app` (MCU R5F, WKUP device manager, C75SS0). The R5 writes 1 through 16 to a non-cacheable page at `0xb0000000`. The DSP sums them and posts the result. The expected hardware check is `PASS: MCU R5F + C75SS0 DDR vector sum = 136 (expected 136)` on the board's debug header. This image does not include Linux, U-Boot, or graphics/video drivers.

When you intend to overwrite a card, run `./flash.py` from the repository root with write access to the SD device. Select the project, then the card by device path, capacity and model. The menu lists unmounted native SD cards and removable USB media large enough for the image. Writing starts only after the erase confirmation.
