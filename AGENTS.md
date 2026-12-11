# Project context

This workspace is for experimenting with the BeagleY-AI development board and learning how to use it.

## Setup

`./setup.py` must download all software required for this repository.
Give each setup stage its own named function in `setup.py`.

## Project layout: `projects/<name>/`

- Each project owns its `Makefile`. Executable `build.sh` and `clean.sh` invoke that Makefile's default target and `clean` target, respectively. Keep SD packaging in `pack-sd.sh`. Share downloaded dependencies through `sdk/`; do not use a root Makefile or a shared base disk image.
- Keep source, linker scripts, and SysConfig inputs in `src/`. For `r5-freertos-dsp`, use `src/{sbl,mcu,dsp,shared}/` and put board-specific generators and patches in `board/`.
- `overlay/` mirrors Linux `/`: `overlay/etc/example.conf` installs as `/etc/example.conf`. `boot/` mirrors the FAT partition root: `boot/extlinux/extlinux.conf` installs as `/extlinux/extlinux.conf` there. Omit `overlay/` for RTOS-only projects and `boot/` when all boot files are generated.

## Build layout: `build/<name>/`

- Write all generated files under the repository-root `build/<name>/`, using the exact project directory name. Keep unstripped binaries, linker maps, generated configuration, and intermediates in `obj/`, grouped by core or boot stage for multicore projects.
- On repackaging, assemble fresh `stage/boot/` (FAT contents) and, for Linux, `stage/rootfs/` (complete root filesystem). Install compiled payloads directly at their target paths and copy in the corresponding source trees (`boot/` and `overlay/`). Retain staging after success so the packaged contents can be inspected.
- Publish the flashable image as `sd.img` beside `build-info.txt` (Git revision and dirty status, SDK and toolchain versions, image SHA-256). `flash.py` discovers `build/<name>/sd.img`; `clean.sh` removes only `build/<name>/`.

## Git commits

- Use Conventional Commits: `type(project): summary` for project-specific
  changes and `type: summary` for repository-wide or shared changes.
- Use the exact directory name under `projects/` as the scope, for example
  `feat(base-linux): build a bootable Linux hello image`.
- Choose the type by intent: `feat` for new functionality, `fix` for bug
  fixes, `docs` for documentation, and `chore` for setup or maintenance.
- Write a short, imperative summary. Keep each commit focused and include
  the code and build rules it needs to work on its own.
