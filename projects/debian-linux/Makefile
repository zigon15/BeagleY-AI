.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
SDK := $(abspath ../../sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08)
KERNEL := $(SDK)/board-support/ti-linux-kernel-6.12.17+git-ti
ROOTS := $(SDK)/linux-devkit/sysroots
CROSS_COMPILE := $(ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-
OUT := $(abspath ../../build/debian-linux)
OBJ := $(OUT)/work/obj
DTB := k3-am67a-beagley-ai.dtb
PARTITION_ID := 0xbee10003
DEBIAN := $(abspath ../../sdk/beagley-ai-debian-13.7-iot-v7.3-k3-arm64-2026-10-24-10gb.ext4)
PASSWORD := $(OUT)/work/debian-password
SKIP_LINUX ?= 0
export SDK KERNEL CROSS_COMPILE OUT OBJ DTB PARTITION_ID DEBIAN PASSWORD
include bootloader.mk

.PHONY: all sd _image _linux clean
all: sd
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

_image: _linux $(DEBIAN) $(PASSWORD)
	uv run --offline --no-project --with dissect.extfs==3.15 fakeroot -- bash pack-sd.sh

$(PASSWORD): | $(OBJ)
	@umask 077; openssl rand -hex 16 > "$@.tmp" && mv "$@.tmp" "$@"

_linux: | $(OBJ)
	+bash build-linux.sh "$(MAKE)" "$(SKIP_LINUX)"

$(OBJ):
	mkdir -p "$@"

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
