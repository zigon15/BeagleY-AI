# Project context

This workspace is for experimenting with the BeagleY-AI development board and learning how to use it.

## README files

- Allow `README.md` only at the repository root and directly in each `projects/<name>/` directory.
- Keep each README concise. Explain what the repository or project does and what makes it interesting, such as a hardware feature, design decision or optimization.
- Prefer measured hardware results to estimates. State what was measured and where the timing starts and ends.
- Omit setup, build, flashing and usage instructions, including command references.

## Setup

`./setup.py` must download all software required for this repository.
Give each setup stage its own named function in `setup.py`.

## Project layout: `projects/<name>/`

- Each project owns its `Makefile`, executable `build.py` and packaging scripts. Always repackage SD. Linux projects own `src/linux/defconfig` and build against read-only SDK sources. `--skip-linux` may reuse only a verified kernel build from that project. `r5-freertos-dsp` supports only SD. `clean.sh` invokes `make clean`. Keep SD packaging in `pack-sd.sh`. Share downloaded dependencies through `sdk/`; do not use a root Makefile or a shared base disk image.
- Keep source, linker scripts, and SysConfig inputs in `src/`. For `r5-freertos-dsp`, use `src/{sbl,app,dsp,shared}/` and put board-specific generators and patches in `board/`.
- `overlay/` mirrors Linux `/`: `overlay/etc/example.conf` installs as `/etc/example.conf`. `boot/` mirrors the FAT partition root: `boot/extlinux/extlinux.conf` installs as `/extlinux/extlinux.conf` there. Omit `overlay/` for RTOS-only projects and `boot/` when all boot files are generated.

## Build layout: `build/<name>/`

- Write generated files under the repository-root `build/<name>/`, using the exact project directory name. Keep debug files and intermediates in `work/obj/`, grouped by core or boot stage for multicore projects.
- Retain FAT contents in `sd/stage/boot/` and, for Linux, the prepared root in `work/stage/rootfs/`. Prepare a fresh root once per build, with the project kernel's modules, payload and `overlay/`. Create the SD root directly from the fakeroot staging tree. Keep Kbuild objects in `work/obj/linux/` and the checked kernel set in `work/linux/`.
- Publish `sd/sd.img` with `sd/build-info.txt` (Git revision and dirty status, SDK and toolchain versions, artifact SHA-256). `flash.py` prefers `sd/sd.img` to legacy `sd.img`. `clean.sh` removes only `build/<name>/`.
- `projects/netboot/` owns the SRAM-only WKUP R5F updater and recovery card. `netboot.py` serves verified artifacts to the paired card. Compatible projects publish their artifacts and checksums in `deploy/`. Preserve `build/netboot/work/netboot.key` across normal builds. Building never configures the host network, runs servers, or writes a device.

## Logging

- Begin firmware UART logs with two newlines and `----- STARTUP {project} -----`, using the project directory name. Use `\r\n` line endings.
- Prefix standalone messages with `@INFO`, `@WARN`, `@ERROR` or `@TASK`. For a block, end the header with `:` and prefix each detail with `-{I}`, `-{W}` or `-{E}` according to its severity.
- End every block with `-COMPLETE\r\n\r\n`, leaving one blank line after the terminator, even on failure. The terminator marks the end of a block, not success.
- Use the same format for host benchmark results. Keep UART printing out of timed loops. Use `rtosPrintf()` for task-safe output and send a complete report in one call.
- Use **1,000,000 baud, 8N1, no flow control** throughout the shared MAIN_UART0 console handoff on the 3-pin JST debug connector: Boot Manager, recovery, RTOS, SPL, TF-A, OP-TEE, U-Boot, Linux and `./uart.sh`. On MCU+ SDK targets use 16× sampling with the 48 MHz clock (divisor 3).

## RTOS Task Monitor

FreeRTOS projects should run a low-priority `monitor` task. Use `uxTaskGetSystemState()` and the FreeRTOS run-time counter every `RTOS_MONITOR_PERIOD_MS` (default 4000). In `r5-freertos-dsp`, `src/app/task_Monitor.c` reports the WKUP R5F scheduler, including the SCI Server tasks, on the shared UART. Keep the MCU R5F out of the boot image.

```text
@TASK RTOS monitor:
----------------------------------------------------------
 HEAP: MinEverFree: 28240 Bytes | CurrentFree: 28240 Bytes
----------------------------------------------------------
Task         State  Prio   MinFree(B)   OK?   CPU%
----------------------------------------------------------
monitor      R      1      2400         OK     0.2%
IDLE         R      0      3104         OK    99.8%
Tmr Svc      B      31     832          OK     0.0%
----------------------------------------------------------
-COMPLETE

```

- Keep the fixed columns and separators. The table is the exception to the detail prefixes.
- CPU% is the task run-time delta divided by the total counter delta, with one decimal place. Print `--` until a previous sample exists.
- `MinFree(B)` is `usStackHighWaterMark * sizeof(StackType_t)`. Report `OVERFLOW?` below 16 free stack words, `LOW` below 32, otherwise `OK`.

## Git commits

- Use Conventional Commits: `type(project): summary` for project-specific
  changes and `type: summary` for repository-wide or shared changes.
- Use the exact directory name under `projects/` as the scope, for example
  `feat(base-linux): build a bootable Linux hello image`.
- Choose the type by intent: `feat` for new functionality, `fix` for bug
  fixes, `docs` for documentation, and `chore` for setup or maintenance.
- Write a short, imperative summary. Keep each commit focused and include
  the code and build rules it needs to work on its own.
