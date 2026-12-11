.DELETE_ON_ERROR:
SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
OUT := ../../build/r5-hello
OBJ := $(OUT)/obj
SDK := ../../sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08
KERNEL := $(SDK)/board-support/ti-linux-kernel-6.12.17+git-ti
ROOTS := $(SDK)/k3r5-devkit/sysroots
CC := $(ROOTS)/x86_64-arago-linux/usr/bin/arm-oe-eabi/arm-oe-eabi-gcc
DTB := k3-am67a-beagley-ai.dtb
BOOT := $(addprefix ../../sdk/beagley-boot/,tiboot3.bin tispl.bin u-boot.img)
IMAGE := $(SDK)/board-support/prebuilt-images/Image-j722s-evm.bin
ROOTFS := $(addprefix $(SDK)/filesystem/tisdk-,tiny-image-j722s-evm.rootfs.tar.xz edgeai-image-j722s-evm.rootfs.tar.xz)

.PHONY: all clean FORCE
all: $(OUT)/sd.img $(OUT)/stage/boot $(OUT)/stage/rootfs $(OUT)/build-info.txt

$(OUT)/sd.img $(OUT)/stage/boot $(OUT)/stage/rootfs $(OUT)/build-info.txt &: $(OBJ)/mcu-r5.elf $(OBJ)/mcu-r5.map $(OBJ)/devicetree/$(DTB) $(OBJ)/layout.sha256 $(BOOT) $(IMAGE) $(ROOTFS) pack-sd.sh Makefile
	fakeroot -- bash pack-sd.sh "$(CC)"

$(OBJ)/mcu-r5.elf $(OBJ)/mcu-r5.map &: src/main.c src/start.S src/mcu-r5.ld $(CC) Makefile | $(OBJ)
	"$(CC)" -mcpu=cortex-r5 -marm -mfloat-abi=soft -ffreestanding -nostdlib -g -Os -Wall -Wextra \
		-Wl,-z,noexecstack,--build-id=none,-T,src/mcu-r5.ld,-Map,$(OBJ)/mcu-r5.map src/main.c src/start.S -o $(OBJ)/mcu-r5.elf

$(OBJ)/devicetree/$(DTB): $(KERNEL)/arch/arm64/boot/dts/ti/$(DTB:.dtb=.dts) Makefile | $(OBJ)/devicetree
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I "$(KERNEL)/include" -MMD -MF $@.d -MT $@ $< -o $@.dts
	dtc -q -I dts -O dtb -o $@ $@.dts

# Include deletions, mode changes, dotfiles and link targets without splitting pathnames.
$(OBJ)/layout.sha256: FORCE | $(OBJ)
	@tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
	tar --sort=name --mtime=@0 --owner=0 --group=0 -cf - boot overlay | sha256sum > "$$tmp"; \
	cmp -s "$$tmp" "$@" || mv "$$tmp" "$@"

$(OBJ) $(OBJ)/devicetree:
	mkdir -p $@

clean:
	rm -rf -- $(OUT)

-include $(OBJ)/devicetree/$(DTB).d
