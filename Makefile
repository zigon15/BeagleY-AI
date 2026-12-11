.DELETE_ON_ERROR:

SDK := sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08
BASE_XZ := sdk/beagley-ai-edge-ai-11.00.00.08-2025-09-06.img.xz
LINUX_ROOTS := $(SDK)/linux-devkit/sysroots
R5_ROOTS := $(SDK)/k3r5-devkit/sysroots
LINUX_CC := $(LINUX_ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-gcc
R5_CC := $(R5_ROOTS)/x86_64-arago-linux/usr/bin/arm-oe-eabi/arm-oe-eabi-gcc

.PHONY: all base-linux r5-hello
all: base-linux r5-hello
base-linux: build/base-linux/sd.img
r5-hello: build/r5-hello/sd.img

build/base-linux/beagley-hello: projects/base-linux/main.c Makefile $(LINUX_CC)
	mkdir -p "$(@D)"
	"$(LINUX_CC)" --sysroot="$(abspath $(LINUX_ROOTS)/aarch64-oe-linux)" -Wall -Wextra -O2 "$<" -o "$@"

build/r5-hello/mcu-r5.elf: projects/r5-hello/main.c projects/r5-hello/start.S projects/r5-hello/mcu-r5.ld Makefile $(R5_CC)
	mkdir -p "$(@D)"
	"$(R5_CC)" -mcpu=cortex-r5 -marm -mfloat-abi=soft -ffreestanding -nostdlib -Os -Wall -Wextra \
		-Wl,-z,noexecstack,--build-id=none,-T,projects/r5-hello/mcu-r5.ld $(filter %.S %.c,$^) -o "$@"

build/base.img: $(BASE_XZ)
	mkdir -p "$(@D)"
	xz -dc "$<" > "$@.tmp" && mv "$@.tmp" "$@"

build/base-linux/sd.img: build/base-linux/beagley-hello build/base.img projects/build_image.py
	python3 projects/build_image.py "$@" "$<" /usr/bin/beagley-hello

build/r5-hello/sd.img: build/r5-hello/mcu-r5.elf build/base.img projects/build_image.py
	python3 projects/build_image.py "$@" "$<" /lib/firmware/j722s-mcu-r5f0_0-fw

$(LINUX_CC) $(R5_CC) $(BASE_XZ):
	@echo "Missing $@. Run ./setup.py and select SDK installation and the BeagleY-AI base SD image." >&2
	@exit 1
