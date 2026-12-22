.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
OUT := $(abspath ../../build/netboot)
OBJ := $(OUT)/work/obj
TOOLS := $(abspath ../../sdk)
MCU := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10/mcu_plus_sdk_j722s_11_02_00_18
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos
ARM := $(TOOLS)/ti-cgt-armllvm_4.0.4.LTS
SIGN := $(MCU)/tools/boot/signing
FW := $(MCU)/source/drivers/sciclient/soc/j722s
CFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s

CARD_DETECT := ../r5-freertos-dsp/board/mmc1-card-detect.patch
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

CRYPTO := $(MCU)/source/networking/mbedtls_library/mbedtls
KEY := $(OUT)/work/netboot.key
IMAGES := a/tiboot3.bin b/tiboot3.bin c/tiboot3.bin
ID_a := 0
ID_b := 1
ID_c := 2
LOADERS := $(addprefix $(OBJ)/,$(IMAGES))
PROBES := $(addprefix $(OBJ)/phase1/,$(IMAGES))
UPDATER := update.c progress.c network.c ethernet.c sd.c sha256.c platform_util.c

.PHONY: all sd phase1 _image _phase1 clean
all: sd
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

phase1:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _phase1

_image: $(LOADERS) pack-sd.sh
	bash pack-sd.sh "$(OUT)/sd" "$(OBJ)" "$(ARM)"

_phase1: $(PROBES) pack-sd.sh layout.env
	bash pack-sd.sh "$(OUT)/phase1/sd" "$(OBJ)/phase1" "$(ARM)" phase1

$(KEY):
	@mkdir -p "$(@D)"
	@umask 077; openssl rand 32 > "$@.tmp" && mv "$@.tmp" "$@"

SHA_MODE ?= fast
.PHONY: check-sha
$(OBJ)/a/sha-mode: check-sha
	@mkdir -p $(@D)
	@echo $(SHA_MODE) | cmp -s - $@ || echo $(SHA_MODE) > $@

$(OBJ)/a/tiboot3.bin: board/pktdma.py board/mmcsd-overlap.patch ../../src/sd_high_speed.h \
		../../src/sd_high_speed.inc $(OBJ)/a/sha-mode \
		$(CRYPTO)/library/sha256.c $(CRYPTO)/library/platform_util.c
$(LOADERS): $(wildcard src/bootstrap/*) layout.env deploy.py $(KEY) $(CARD_DETECT) $(MMC)
$(LOADERS): EXTRA_FILES = mmcsd_v0.c $(if $(filter a,$*),$(UPDATER))
$(LOADERS): EXTRA_DEFINES := -DMBEDTLS_CONFIG_FILE=\"sha_config.h\"
$(PROBES): EXTRA_DEFINES := -DROM_PROBE

# Separate build and signing directories: TI's signing tool uses fixed temporary names.
$(LOADERS) $(PROBES): $(OBJ)/%/tiboot3.bin: src/bootstrap/main.c src/bootstrap/bootstrap.syscfg ../../src/console-uart.h Makefile board/sram.patch \
		$(SBL)/ti-arm-clang/linker.cmd $(SBL)/ti-arm-clang/makefile \
		$(SIGN)/rom_image_gen.py $(SIGN)/app_degenerateKey.pem \
		$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin \
		$(CFG)/boardcfg_blob.bin $(CFG)/boardcfg_sbldata_blob.bin
	mkdir -p $(@D)
	cp ../../src/console-uart.h $(@D)/
	tr -d '\r' < $(SBL)/ti-arm-clang/linker.cmd > $(@D)/linker.cmd
	patch -s --fuzz=0 $(@D)/linker.cmd < board/sram.patch
	# The ROM probes need neither SD access nor the updater's pairing key.
	if [ -n "$(filter $(PROBES),$@)" ]; then \
		cp src/bootstrap/main.c $(@D)/; \
	else \
		set -e; \
		cp src/bootstrap/*.[ch] $(CRYPTO)/library/sha256.c $(CRYPTO)/library/platform_util.c $(@D)/; \
		python3 -B deploy.py header $(KEY) > $(@D)/layout.h; \
		tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c; \
		patch -s --fuzz=0 --no-backup-if-mismatch $(@D)/mmcsd_v0.c < $(CARD_DETECT); \
	fi
	if [ "$*" = a ]; then \
		set -e; \
		cp ../../src/sd_high_speed.h $(@D)/; \
		patch -s --fuzz=0 --no-backup-if-mismatch $(@D)/mmcsd_v0.c < board/mmcsd-overlap.patch; \
		cat ../../src/sd_high_speed.inc >> $(@D)/mmcsd_v0.c; \
	fi
	cp src/bootstrap/bootstrap.syscfg $(@D)/example.syscfg
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -C $(@D) -f firmware.mk MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) \
		SYSCFG_PATH=$(TOOLS)/sysconfig_1.26.2 CGT_TI_ARM_CLANG_PATH=$(ARM) PROFILE=release \
		--eval='sha256.obj: private CFLAGS += $(if $(filter small,$(SHA_MODE)),-Os -DNETBOOT_SMALL_SHA,-O3)' \
		DEFINES_release='-DLOADER_ID=$(ID_$(notdir $*)) $(EXTRA_DEFINES)' \
		INCLUDE_release='-I. -I$(CRYPTO)/include -I$(CRYPTO)/library' \
		FILES_release='$(EXTRA_FILES)' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=sbl.bin sbl.bin
	$(if $(filter a,$*),python3 board/pktdma.py $(CFG) $(@D))
	cd $(@D) && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin $(if $(filter a,$*),sbl-net.bin,sbl.bin) --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob $(if $(filter a,$*),.,$(CFG))/boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob $(if $(filter a,$*),.,$(CFG))/boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(SIGN)/app_degenerateKey.pem --rom-image $@
	openssl x509 -inform DER -in $@ -noout

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
