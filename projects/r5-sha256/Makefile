.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
ROOT := $(abspath ../..)
OUT := $(ROOT)/build/r5-sha256
OBJ := $(OUT)/work/obj/wkup
HOST := $(OUT)/work/obj/host
TOOLS := $(ROOT)/sdk
ARM := $(TOOLS)/ti-cgt-armllvm_4.0.4.LTS
MCU := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10/mcu_plus_sdk_j722s_11_02_00_18
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos/ti-arm-clang
SIGN := $(MCU)/tools/boot/signing
FW := $(MCU)/source/drivers/sciclient/soc/j722s
CFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s
CRYPTO := $(MCU)/source/networking/mbedtls_library/mbedtls
SHA := $(CRYPTO)/library/sha256.c $(CRYPTO)/library/platform_util.c
SA := $(ROOT)/src/sa3ul
INC := -I$(CRYPTO)/include -I$(CRYPTO)/library -I$(SA)
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

.PHONY: sd _image test clean
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

_image: $(OBJ)/tiboot3.bin pack-sd.sh
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(ARM)"
	cd $(ROOT) && python3 -B -c 'from projects.netboot import deploy; from pathlib import Path; deploy.snapshot("r5-sha256", Path("$(OUT)/sd/sd.img"))'

$(OBJ)/sbl.bin: $(wildcard src/* $(SA)/*) ../../src/console-uart.h ../../src/r5-line.inc Makefile $(SBL)/makefile $(SBL)/linker.cmd $(SHA)
	mkdir -p $(@D)
	cp src/*.[ch] $(SA)/*.[ch] ../../src/console-uart.h ../../src/r5-line.inc $(SHA) $(@D)/
	cp src/sha.syscfg $(@D)/example.syscfg
	tr -d '\r' < $(SBL)/linker.cmd > $(@D)/linker.cmd
	patch -s --fuzz=0 $(@D)/linker.cmd < src/sram.patch
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/makefile > $(@D)/firmware.mk
	$(MAKE) -C $(@D) -f firmware.mk MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) \
		SYSCFG_PATH=$(TOOLS)/sysconfig_1.26.2 CGT_TI_ARM_CLANG_PATH=$(ARM) PROFILE=release \
		--eval='sha256.obj: private CFLAGS += -O3' \
		DEFINES_release='-DMBEDTLS_CONFIG_FILE=\"sha_config.h\"' INCLUDE_release='-I. $(INC)' \
		FILES_release='console.c line.c fragments.c sa3ul.c pktdma.c sha256.c platform_util.c' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(OBJ)/tiboot3.bin: $(OBJ)/sbl.bin board/pktdma.py $(CFG)/boardcfg_blob.bin $(CFG)/boardcfg_sbldata_blob.bin \
		$(SIGN)/rom_image_gen.py $(SIGN)/app_degenerateKey.pem $(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin
	python3 board/pktdma.py $(CFG) $(@D)
	cd $(@D) && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin sha.bin --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(SIGN)/app_degenerateKey.pem --rom-image $@
	openssl x509 -inform DER -in $@ -noout

test:
	mkdir -p $(HOST)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc -I../../src $(INC) '-DMBEDTLS_CONFIG_FILE="sha_config.h"' \
		tests/test.c src/console.c src/line.c src/fragments.c $(SA)/sa3ul.c $(SHA) -o $(HOST)/test
	$(HOST)/test
	$(HOST)/test busy
	$(HOST)/test short
	$(HOST)/test trailer
	$(HOST)/test exhaust
	$(HOST)/test compare
	$(HOST)/test mixed
	$(HOST)/test reject
	$(HOST)/test mismatch
	$(HOST)/test diag-pass
	$(HOST)/test diag-reject
	$(HOST)/test diag-digest
	$(HOST)/test diag-readable
	$(HOST)/test diag-skip
	$(HOST)/test diag-route
	$(HOST)/test diag-timeout
	$(HOST)/test diag-data
	$(HOST)/test diag-board
	$(HOST)/test diag-resolved
	$(HOST)/test reuse
	$(HOST)/test changed
	$(HOST)/test explicit
	$(HOST)/test drain
	$(HOST)/test editor
	$(HOST)/test fragments
	$(HOST)/test fragment-reject
	$(HOST)/test fragment-failure
	$(HOST)/test sweep

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
