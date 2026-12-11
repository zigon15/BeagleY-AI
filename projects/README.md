# BeagleY-AI examples

On a Linux x86-64 host, run `./setup.py` from the repository root. Select **Extract and install the SDK locally** and **Download the BeagleY-AI base SD image**. Then run `make -j2` to cross-compile both examples and build their SD images. The build uses GNU Make, Python 3, `xz`, `sfdisk` and `debugfs`; it needs neither root nor an SD card.

| Make target | SD image | On the board |
| --- | --- | --- |
| `base-linux` | `build/base-linux/sd.img` | Run `beagley-hello` at the Linux prompt to print the hostname, kernel and CPU architecture. |
| `r5-hello` | `build/r5-hello/sd.img` | The MCU R5F0_0 firmware writes a greeting to its remoteproc trace, then waits for interrupts. Linux still runs on the A53 cores. |

Both images retain the boot partition and root filesystem from [BeagleBoard's BeagleY-AI release](https://www.beagleboard.org/distros/beagley-ai-ti-sdk-edge-ai-11-00-00-08-2025-09-06). The R5 project installs an ELF at `/lib/firmware/j722s-mcu-r5f0_0-fw`, the MCU firmware path used by the image's bootloader. To read its greeting as root on the board:

```sh
for core in /sys/class/remoteproc/remoteproc*; do
    if [ "$(cat "$core/name")" = "79000000.r5f" ]; then
        cat "/sys/kernel/debug/remoteproc/${core##*/}/trace0"
    fi
done
```

When you intend to overwrite a card, run `./flash.py` from the repository root with write access to the SD device. Select the project, then the card by device path, capacity and model. The menu lists unmounted native SD cards and removable USB media large enough for the image. Writing starts only after the erase confirmation.
