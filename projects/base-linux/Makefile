.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
SDK := $(abspath ../../sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08)
KERNEL := $(SDK)/board-support/ti-linux-kernel-6.12.17+git-ti
ROOTS := $(SDK)/linux-devkit/sysroots
CROSS_COMPILE := $(ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-
OUT := $(abspath ../../build/base-linux)
OBJ := $(OUT)/work/obj
DTB := k3-am67a-beagley-ai.dtb
PARTITION_ID := 0xbee10001
PAYLOAD_CC := $(CROSS_COMPILE)gcc
SKIP_LINUX ?= 0
export SDK KERNEL CROSS_COMPILE OUT OBJ DTB PARTITION_ID PAYLOAD_CC
include bootloader.mk

.PHONY: all sd ethernet netboot-sd package _image _linux _netboot-sd clean
all: sd
sd ethernet: package
# Serialize the whole build (including kernel cache publication) against clean
# and other invocations. sd + ethernet share one parallel prerequisite graph.
package:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image WITH_ETHERNET=$(if $(filter ethernet,$(MAKECMDGOALS)),1,0)

_image: _linux $(OBJ)/beagley-hello _netboot-sd
	fakeroot -- bash pack-sd.sh "$(WITH_ETHERNET)"

# One bootstrap card can start any hosted Linux project. This target also
# works from clean without compiling a kernel or extracting a rootfs.
netboot-sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _netboot-sd

NETBOOT_SD := $(OUT)/netboot-sd
_netboot-sd: $(NETBOOT_SD)/sd.img $(NETBOOT_SD)/build-info.txt $(NETBOOT_SD)/stage/boot
$(OUT)/work/netboot.key:
	@mkdir -p "$(@D)"
	@umask 077; openssl rand -hex 16 > "$@.tmp" && mv "$@.tmp" "$@"

$(NETBOOT_SD)/sd.img $(NETBOOT_SD)/build-info.txt $(NETBOOT_SD)/stage/boot &: $(SPL_R5) $(SPL_A53) $(UBOOT) $(OUT)/work/netboot.key src/netboot/uEnv.txt pack-sd.sh Makefile
	bash pack-sd.sh netboot-sd

_linux: | $(OBJ)
	+bash build-linux.sh "$(MAKE)" "$(SKIP_LINUX)"

$(OBJ)/beagley-hello: src/main.c $(PAYLOAD_CC) Makefile | $(OBJ)
	"$(PAYLOAD_CC)" --sysroot="$(ROOTS)/aarch64-oe-linux" -g -O2 -Wall -Wextra $< -o $@

$(OBJ):
	mkdir -p "$@"

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
