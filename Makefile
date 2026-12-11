.DELETE_ON_ERROR:

SDK := sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08
BASE_XZ := sdk/beagley-ai-edge-ai-11.00.00.08-2025-09-06.img.xz
LINUX_ROOTS := $(SDK)/linux-devkit/sysroots
LINUX_CC := $(LINUX_ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-gcc

.PHONY: all base-linux
all: base-linux
base-linux: build/base-linux/sd.img

build/base-linux/beagley-hello: projects/base-linux/main.c Makefile $(LINUX_CC)
	mkdir -p "$(@D)"
	"$(LINUX_CC)" --sysroot="$(abspath $(LINUX_ROOTS)/aarch64-oe-linux)" -Wall -Wextra -O2 "$<" -o "$@"

build/base.img: $(BASE_XZ)
	mkdir -p "$(@D)"
	xz -dc "$<" > "$@.tmp" && mv "$@.tmp" "$@"

build/base-linux/sd.img: build/base-linux/beagley-hello build/base.img projects/build_image.py
	python3 projects/build_image.py "$@" "$<" /usr/bin/beagley-hello

$(LINUX_CC) $(BASE_XZ):
	@echo "Missing $@. Run ./setup.py and select SDK installation and the BeagleY-AI base SD image." >&2
	@exit 1
