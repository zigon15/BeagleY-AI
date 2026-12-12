# Project context

This workspace is for experimenting with the BeagleY-AI development board and learning how to use it.

Do not create README files anywhere in this repository.

## Setup

`./setup.py` must download all software required for this repository.
Give each setup stage its own named function in `setup.py`.

## Project layout: `projects/<name>/`

- Each project owns its `Makefile`, executable `build.py` and packaging scripts. Always repackage SD; `ethernet` also produces a network bundle. Linux projects own `src/linux/defconfig` and build against read-only SDK sources. `--skip-linux` may reuse only a verified kernel build from that project. `r5-freertos-dsp` supports only SD. `clean.sh` invokes `make clean`. Keep SD packaging in `pack-sd.sh`. Share downloaded dependencies through `sdk/`; do not use a root Makefile or a shared base disk image.
- Keep source, linker scripts, and SysConfig inputs in `src/`. For `r5-freertos-dsp`, use `src/{sbl,mcu,dsp,shared}/` and put board-specific generators and patches in `board/`.
- `overlay/` mirrors Linux `/`: `overlay/etc/example.conf` installs as `/etc/example.conf`. `boot/` mirrors the FAT partition root: `boot/extlinux/extlinux.conf` installs as `/extlinux/extlinux.conf` there. Omit `overlay/` for RTOS-only projects and `boot/` when all boot files are generated.

## Build layout: `build/<name>/`

- Write generated files under the repository-root `build/<name>/`, using the exact project directory name. Keep debug files and intermediates in `work/obj/`, grouped by core or boot stage for multicore projects.
- Retain FAT contents in `sd/stage/boot/` and, for Linux, the prepared root in `work/stage/rootfs/`. Prepare a fresh root once per build, with the project kernel's modules, payload and `overlay/`. Make the SD root and Ethernet archive from the same fakeroot staging tree; retain `work/rootfs.tar`. Keep Kbuild objects in `work/obj/linux/` and the checked kernel set in `work/linux/`.
- Publish `sd/sd.img` or `ethernet/{rootfs.tar,tftp/Image,tftp/k3-am67a-beagley-ai.dtb}`, with a `build-info.txt` in the target directory (Git revision and dirty status, SDK and toolchain versions, artifact SHA-256). `flash.py` prefers `sd/sd.img` to legacy `sd.img`. `clean.sh` removes only `build/<name>/`.
- The explicit `base-linux` target `netboot-sd` packages only the boot chain and `uEnv.txt` in `netboot-sd/sd.img`. Keep it separate from full SD images. The bootstrap gets a LAN lease via DHCP and pulls the host's selected bundle; building never configures the host network, runs servers, or writes a device.

## Git commits

- Use Conventional Commits: `type(project): summary` for project-specific
  changes and `type: summary` for repository-wide or shared changes.
- Use the exact directory name under `projects/` as the scope, for example
  `feat(base-linux): build a bootable Linux hello image`.
- Choose the type by intent: `feat` for new functionality, `fix` for bug
  fixes, `docs` for documentation, and `chore` for setup or maintenance.
- Write a short, imperative summary. Keep each commit focused and include
  the code and build rules it needs to work on its own.
