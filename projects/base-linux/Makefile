.DELETE_ON_ERROR:
SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
OUT := ../../build/base-linux
OBJ := $(OUT)/obj
SDK := ../../sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08
KERNEL := $(SDK)/board-support/ti-linux-kernel-6.12.17+git-ti
ROOTS := $(SDK)/linux-devkit/sysroots
CC := $(ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-gcc
DTB := k3-am67a-beagley-ai.dtb
BOOT := $(addprefix ../../sdk/beagley-boot/,tiboot3.bin tispl.bin u-boot.img)
IMAGE := $(SDK)/board-support/prebuilt-images/Image-j722s-evm.bin
ROOTFS := $(SDK)/filesystem/tisdk-tiny-image-j722s-evm.rootfs.tar.xz

.PHONY: all clean FORCE
all: $(OUT)/sd.img $(OUT)/stage/boot $(OUT)/stage/rootfs $(OUT)/build-info.txt

$(OUT)/sd.img $(OUT)/stage/boot $(OUT)/stage/rootfs $(OUT)/build-info.txt &: $(OBJ)/beagley-hello $(OBJ)/devicetree/$(DTB) $(OBJ)/layout.sha256 $(BOOT) $(IMAGE) $(ROOTFS) pack-sd.sh Makefile
	fakeroot -- bash pack-sd.sh "$(CC)"

$(OBJ)/beagley-hello: src/main.c $(CC) Makefile | $(OBJ)
	"$(CC)" --sysroot="$(abspath $(ROOTS)/aarch64-oe-linux)" -g -O2 -Wall -Wextra $< -o $@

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
