# BeagleY-AI examples

On a Linux x86-64 host, run `./setup.py` and choose the inputs for your project:

- **Linux examples:** select **Extract and install the SDK locally** and **Prepare BeagleY-AI boot files and SD tools**. Rerun the second stage if you previously downloaded prebuilt boot binaries: it now provides pinned U-Boot source, TI firmware and host Python tools. On Debian/Ubuntu, **Cache Linux kernel build host tools** downloads the native build and packaging dependencies into `sdk/kernel-build-debs/`. If needed, install them with `sudo apt-get --no-download --no-install-recommends -o "Dir::Cache::archives=$PWD/sdk/kernel-build-debs" install build-essential bc bison flex pkg-config libssl-dev libelf-dev kmod fakeroot xz-utils rsync fdisk e2fsprogs python3-dev libgnutls28-dev uuid-dev openssl device-tree-compiler`.
- **Standalone RTOS example:** select **Prepare standalone R5 FreeRTOS and DSP SDK**. This uses the J722S RTOS SDK, TI Arm and C7000 compilers, and SysConfig. The host also needs GNU Make, Bash, Python 3, OpenSSL and `sfdisk`. Setup provides mtools locally via `dpkg-deb` if needed.

```sh
./projects/base-linux/build.py                   # checkbox: update Linux / also package Ethernet
./projects/base-linux/build.py sd -j4            # first build; no prompts
./projects/base-linux/build.py ethernet --skip-linux  # fresh SD + Ethernet; reuse this kernel
./projects/r5-hello/build.py sd ethernet -j4     # first R5 Linux build
./projects/r5-hello/build.py sd --skip-linux -j4 # after editing R5 firmware
./projects/r5-freertos-dsp/build.py              # SD only, no prompts
```

Every successful build repackages SD, even with no source changes. Linux builds always update the payload and assemble a fresh root filesystem. Ethernet is an additional output from that same run. An SD-only run leaves any earlier Ethernet bundle intact. In the menu, uncheck both options to reuse Linux and build just the SD image. `make` defaults to SD and incremental kernel compilation; `make ethernet SKIP_LINUX=1 -j4` uses the same fast path as Python. `clean.sh` removes only that project's outputs, including its cached kernel. Building needs neither root nor a board and never flashes media or configures host services.

### Serial console: 40-pin expansion header

With the board off, wire a **3.3 V USB–UART adapter** to the physical header pins:

| Board pin | Adapter |
| --- | --- |
| 8 (MAIN_UART1 TX) | RX |
| 10 (MAIN_UART1 RX) | TX |
| 6 (ground) | GND |

Leave VCC disconnected. Open the adapter at **115200 8N1, no flow control**, before applying board power via USB-C. For example: `tio -b 115200 -f none /dev/serial/by-id/<adapter>`.

On a rebuilt Linux SD image, interrupt the U-Boot countdown from this terminal and type `boot`. The same terminal should show early kernel messages and a login prompt; check `cat /proc/cmdline` for `console=ttyS1,115200n8`. Log in as `root` and run `beagley-hello` on `base-linux`. The immutable boot ROM and TI firmware are not project console stages. An older SD card with the stock bootloader still uses the 3-pin JST for U-Boot even if you replace the Linux kernel.

### Per-project Linux configuration

Edit `projects/<project>/src/linux/defconfig` to change kernel options for that project. Each defconfig starts from the pinned SDK kernel's built-in configuration, keeping the loadable modules used by that example: IPv6 on both, plus mailbox and R5 remoteproc on `r5-hello`. The release suffixes are `-base-linux` and `-r5-hello`. Kernel source and compilers in `sdk/` are shared read-only; all Kbuild objects (including `vmlinux` and the expanded `.config`) live in `build/<project>/work/obj/linux/`. Every enabled loadable module is installed from this kernel, stripped for the target, and indexed by `depmod`.

A successful kernel build retains the matched `Image`, DTB, module archive, release, expanded configuration, inputs and checksums in `work/linux/`. `--skip-linux` verifies that set without invoking Kbuild. A missing, damaged or stale cache is an error: run the same command without `--skip-linux`. There is no SDK binary kernel fallback.

Edit code in `projects/<project>/src/`. For Linux projects, `overlay/` mirrors the target root and `boot/` mirrors the FAT partition. For example, `overlay/etc/example.conf` becomes `/etc/example.conf`. Overlay files take precedence over files installed earlier; use the canonical `usr/bin/` and `usr/lib/` paths on the merged-`/usr` rootfs.

Under `build/<project>/`, inspect `sd/stage/boot/` and (for Linux) `work/stage/rootfs/` to see what was packaged. `work/obj/` holds unstripped programs, device-tree intermediates or per-core linker maps and generated configuration. Linux SD and Ethernet use the same `work/rootfs.tar`; `tar --numeric-owner -tvf` shows the packaged ownership, which can differ from the host's view of staging. Each target's `build-info.txt` records versions and artifact checksums.

| Build command (from repository root) | SD image | On the board |
| --- | --- | --- |
| `./projects/base-linux/build.py sd` | `build/base-linux/sd/sd.img` | Run `beagley-hello` at the Linux prompt to print the hostname, kernel and CPU architecture. |
| `./projects/r5-hello/build.py sd` | `build/r5-hello/sd/sd.img` | The MCU R5F0_0 firmware writes a greeting to its remoteproc trace, then waits for interrupts. Linux still runs on the A53 cores. |
| `./projects/r5-freertos-dsp/build.py sd` | `build/r5-freertos-dsp/sd/sd.img` | FreeRTOS on MCU R5F requests a sum from C75SS0 via DDR and reports it on the 40-pin header UART. No A53 boot. Its bootloader opens `/sd0/app`, so Ethernet is unsupported. |

Both Linux projects also produce `ethernet/tftp/{Image,k3-am67a-beagley-ai.dtb}` and `ethernet/rootfs.tar`. See [Boot base-linux over Ethernet once](manual-network-boot.md) for host setup, UART capture, U-Boot commands and the SD fallback check.

Each Linux project builds its R5 SPL, A53 SPL, U-Boot, TF-A and OP-TEE under `work/obj/boot/`. `src/linux/header-uart.dtsi` supplies the console pinmux for both U-Boot and Linux; `src/boot/header-uart.patch` adds the R5 SPL clock/power mappings and selects the board console. SD images start at 193 MiB; partitions grow for larger payloads. `r5-hello` installs its firmware at `/lib/firmware/j722s-mcu-r5f0_0-fw`. Its `r5-hello-console.service` reads the MCU's remoteproc trace and prints the greeting to the Linux console. Only Linux drives the pins. To reread the greeting:

```sh
r5-hello-trace
```

The standalone project targets a stock **HS-FS** BeagleY-AI. Its FAT boot partition contains `tiboot3.bin` (WKUP R5 SD bootloader with TI system firmware and BeagleY-AI LPDDR4 configuration) and `app` (MCU R5F, WKUP device manager, C75SS0). The bootloader prints `BeagleY-AI: loading RTOS firmware from SD` on the header UART, then hands the port to FreeRTOS. The R5 writes 1 through 16 to a non-cacheable page at `0xb0000000`. The DSP sums them and posts the result. The expected UART output is `PASS: MCU R5F + C75SS0 DDR vector sum = 136 (expected 136)`. This image does not include Linux, U-Boot, or graphics/video drivers.

To flash a card, run **`sudo ./flash.py`** from the repository root. It uses the system Python and offers numbered choices when Questionary is unavailable; `uv` is not required under `sudo`. If your user already has write access, `./flash.py` also works. Select the project, then the card by device path, capacity and model. The menu lists only unmounted, writable SD cards or removable USB media large enough for the image. It prefers `sd/sd.img` to the legacy `sd.img`. Writing starts only after the erase confirmation; pressing Enter at that prompt cancels.
