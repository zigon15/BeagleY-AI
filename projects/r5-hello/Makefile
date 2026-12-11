.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
SDK := $(abspath ../../sdk/ti-processor-sdk-linux-edgeai-j722s-evm-11_00_00_08)
KERNEL := $(SDK)/board-support/ti-linux-kernel-6.12.17+git-ti
ROOTS := $(SDK)/linux-devkit/sysroots
CROSS_COMPILE := $(ROOTS)/x86_64-arago-linux/usr/bin/aarch64-oe-linux/aarch64-oe-linux-
OUT := $(abspath ../../build/r5-hello)
OBJ := $(OUT)/work/obj
DTB := k3-am67a-beagley-ai.dtb
PARTITION_ID := 0xbee10002
PAYLOAD_CC := $(SDK)/k3r5-devkit/sysroots/x86_64-arago-linux/usr/bin/arm-oe-eabi/arm-oe-eabi-gcc
SKIP_LINUX ?= 0
export SDK KERNEL CROSS_COMPILE OUT OBJ DTB PARTITION_ID PAYLOAD_CC
include bootloader.mk

.PHONY: all sd ethernet package _image _linux clean
all: sd
sd ethernet: package
package:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image WITH_ETHERNET=$(if $(filter ethernet,$(MAKECMDGOALS)),1,0)

_image: _linux $(OBJ)/mcu-r5.elf $(OBJ)/mcu-r5.map
	fakeroot -- bash pack-sd.sh "$(WITH_ETHERNET)"

_linux: | $(OBJ)
	+bash build-linux.sh "$(MAKE)" "$(SKIP_LINUX)"

$(OBJ)/mcu-r5.elf $(OBJ)/mcu-r5.map &: src/main.c src/start.S src/mcu-r5.ld $(PAYLOAD_CC) Makefile | $(OBJ)
	"$(PAYLOAD_CC)" -mcpu=cortex-r5 -marm -mfloat-abi=soft -ffreestanding -nostdlib -g -Os -Wall -Wextra \
		-Wl,-z,noexecstack,--build-id=none,-T,src/mcu-r5.ld,-Map,$(OBJ)/mcu-r5.map src/main.c src/start.S -o $(OBJ)/mcu-r5.elf

$(OBJ):
	mkdir -p "$@"

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
