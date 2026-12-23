.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
ROOT := $(abspath ../..)
OUT := $(ROOT)/build/netboot
OBJ := $(OUT)/work/obj
P3 := $(OBJ)/a
TOOLS := $(ROOT)/sdk
MCU := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10/mcu_plus_sdk_j722s_11_02_00_18
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos/ti-arm-clang
ARM := $(TOOLS)/ti-cgt-armllvm_4.0.4.LTS
SIGN := $(MCU)/tools/boot/signing
FW := $(MCU)/source/drivers/sciclient/soc/j722s
CFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s

CARD_DETECT := ../r5-freertos-dsp/board/mmc1-card-detect.patch
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
UART := $(MCU)/source/drivers/uart/v0/uart_v0.c
DDR := $(TOOLS)/beagley-boot/k3-am67a-beagley-ddr-lp4.dtsi
REGS := $(MCU)/source/drivers/ddr/v1/soc/j722s/board_ddrReginit.h
DDR_GEN := ../r5-freertos-dsp/board/board-ddr.py
DDR_DRIVER := $(MCU)/source/drivers/ddr/v1/ddr.c
CRYPTO := $(MCU)/source/networking/mbedtls_library/mbedtls
SHA := $(CRYPTO)/library/sha256.c $(CRYPTO)/library/platform_util.c
SA := $(ROOT)/src/sa3ul
KERNEL := $(MCU)/source/kernel/freertos
KMAKE := makefile.j722s.r5f.ti-arm-clang
RTOS := $(OBJ)/kernel/freertos.j722s.r5f.ti-arm-clang.release.lib
PORT := $(KERNEL)/portable/TI_ARM_CLANG/ARM_CR5F
VECTOR := $(KERNEL)/dpl/r5/HwiP_armv7r_vectors_freertos_sbl_asm.S
FLAGS := MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) PROFILE=release \
	SYSCFG_PATH=$(TOOLS)/sysconfig_1.26.2 CGT_TI_ARM_CLANG_PATH=$(ARM)
MANAGER_FILES := pipeline.c memory.c ddr.c irq.c monitor.c line.c menu.c uart-rx.c uart_v0.c \
	update.c progress.c network.c ethernet.c sd.c mmcsd_v0.c accelerator.c sa3ul.c \
	pktdma.c sha256.c platform_util.c
MANAGER_SRC := $(filter-out src/bootstrap/main.c,$(wildcard src/bootstrap/*.[ch])) $(wildcard src/rtos/*.[ch])
SHARED := src/shared/bootstrap.syscfg src/shared/boot-mode.h ../../src/console-uart.h board/sram.patch
SIGN_INPUTS := $(SIGN)/rom_image_gen.py $(SIGN)/app_degenerateKey.pem \
	$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin \
	$(CFG)/boardcfg_blob.bin $(CFG)/boardcfg_sbldata_blob.bin
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

KEY := $(OUT)/work/netboot.key
IMAGES := a/tiboot3.bin b/tiboot3.bin c/tiboot3.bin
ID_a := 0
ID_b := 1
ID_c := 2
LOADERS := $(addprefix $(OBJ)/,$(IMAGES))
PROBES := $(addprefix $(OBJ)/phase1/,$(IMAGES))

.PHONY: all sd phase1 test _image _phase1 clean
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
$(P3)/sha-mode: check-sha
	@mkdir -p $(@D)
	@echo $(SHA_MODE) | cmp -s - $@ || echo $(SHA_MODE) > $@

# All firmware variants use separate signing directories: TI's tool uses
# fixed temporary names. Only P3 gets the patched DMA resource tables.
define sign
	cd $(@D) && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin $(1) --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob $(2)/boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob $(2)/boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(SIGN)/app_degenerateKey.pem --rom-image $@
	openssl x509 -inform DER -in $@ -noout
endef

# The RX lab reuses the same port and board setup in its own object tree.
$(RTOS): $(KERNEL)/$(KMAKE) src/rtos/FreeRTOSConfig.h Makefile $(APP_CONFIG)
	rm -rf -- $(@D)/obj $@
	$(MAKE) -C $(KERNEL) -f $(KMAKE) $(FLAGS) CFLAGS_release='-Oz -I$(CURDIR)/src/rtos $(APP_FLAGS)' \
		FILES='$$(filter-out heap_4.c,$$(FILES_common))' \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

# The permanent Boot Manager is the only loader built with the card key.
$(P3)/sbl.bin: $(MANAGER_SRC) $(APP_SRC) $(APP_CONFIG) $(SHARED) src/rtos/console.syscfg src/rtos/start.S \
		$(wildcard $(SA)/*) $(RTOS) $(VECTOR) $(SHA) $(KEY) $(P3)/sha-mode \
		$(DDR_GEN) $(DDR) $(REGS) $(DDR_DRIVER) board/ddr-recovery.patch \
		deploy.py layout.env board/mmcsd-overlap.patch board/uart-rx.patch board/rtos.patch \
		$(SBL)/linker.cmd $(SBL)/makefile $(MMC) $(UART) $(CARD_DETECT) \
		../../src/sd_high_speed.h ../../src/sd_high_speed.inc ../../src/r5-line.inc Makefile
	mkdir -p $(@D)
	cp $(MANAGER_SRC) $(APP_SRC) src/shared/boot-mode.h $(SA)/*.[ch] $(SHA) ../../src/console-uart.h \
		../../src/sd_high_speed.h ../../src/r5-line.inc src/rtos/start.S $(@D)/
	python3 -B deploy.py header $(KEY) > $(@D)/layout.h
	python3 $(DDR_GEN) $(DDR) $(REGS) > $(@D)/board-ddr.h
	tr -d '\r' < $(DDR_DRIVER) > $(@D)/ddr.c
	patch -s --fuzz=0 $(@D)/ddr.c < board/ddr-recovery.patch
	cat src/shared/bootstrap.syscfg src/rtos/console.syscfg > $(@D)/example.syscfg
	tr -d '\r' < $(SBL)/linker.cmd > $(@D)/linker.cmd
	patch -s --fuzz=0 $(@D)/linker.cmd < board/sram.patch
	patch -s --fuzz=0 $(@D)/linker.cmd < board/rtos.patch
	tr -d '\r' < $(UART) > $(@D)/uart_v0.c
	patch -s --fuzz=0 $(@D)/uart_v0.c < board/uart-rx.patch
	tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < $(CARD_DETECT)
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < board/mmcsd-overlap.patch
	sed -i '0,/netboot_sd_poll();/s/netboot_sd_poll();/rtos_sd_wait();/' $(@D)/mmcsd_v0.c
	sed -i '/extern void netboot_sd_poll/a extern void rtos_sd_wait(void);' $(@D)/mmcsd_v0.c
	cat ../../src/sd_high_speed.inc >> $(@D)/mmcsd_v0.c
	sed 's/\.long _c_int00_sbl/.long enableBtcm/' $(VECTOR) > $(@D)/vectors.S
	grep -q 'long enableBtcm' $(@D)/vectors.S
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' -e 's|$${MCU_PLUS_SDK_PATH}/source/kernel/nortos/lib|../kernel|g' \
		-e '/source\/fs\/freertos_fat\/portable\/nortos/d' \
		-e 's|nortos\.j722s|freertos.j722s|g' $(SBL)/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(FLAGS) CFLAGS_release='-Oz -I. $(APP_FLAGS)' \
		--eval='sha256.obj: private CFLAGS += $(if $(filter small,$(SHA_MODE)),-Os -DNETBOOT_SMALL_SHA,-O3)' \
		--eval='network.obj: private CFLAGS += -O2' \
		--eval='ti_drivers_config.obj: private DEFINES += -DDDR_init=updaterTrain' \
		DEFINES_release='-DMBEDTLS_CONFIG_FILE=\"sha_config.h\" -DSA3UL_BOOT -DNETBOOT_RTOS' \
		INCLUDE_release='-I$(KERNEL)/FreeRTOS-Kernel/include -I$(PORT) -I$(CRYPTO)/include -I$(CRYPTO)/library' \
		FILES_release='$(filter-out $(APP_EXCLUDE),$(MANAGER_FILES)) $(notdir $(filter %.c,$(APP_SRC)))' \
		ASMFILES_release='vectors.S start.S' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(P3)/tiboot3.bin: $(P3)/sbl.bin board/pktdma.py $(SIGN_INPUTS)
	python3 board/pktdma.py $(CFG) $(@D)
	$(call sign,sbl-net.bin,.)

RAW := $(filter-out $(P3)/tiboot3.bin,$(LOADERS))
$(RAW): layout.env deploy.py $(CARD_DETECT) $(MMC)
$(RAW): EXTRA_FILES = mmcsd_v0.c
$(PROBES): EXTRA_DEFINES := -DROM_PROBE

# Test, recovery and ROM probe firmware remain SRAM-only.
$(RAW) $(PROBES): $(OBJ)/%/tiboot3.bin: src/bootstrap/main.c $(SHARED) Makefile \
		$(SBL)/linker.cmd $(SBL)/makefile $(SIGN_INPUTS)
	mkdir -p $(@D)
	cp ../../src/console-uart.h src/shared/boot-mode.h src/bootstrap/main.c $(@D)/
	tr -d '\r' < $(SBL)/linker.cmd > $(@D)/linker.cmd
	patch -s --fuzz=0 $(@D)/linker.cmd < board/sram.patch
	if [ -n "$(filter $(RAW),$@)" ]; then \
		set -e; \
		python3 -B deploy.py layout > $(@D)/layout.h; \
		tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c; \
		patch -s --fuzz=0 --no-backup-if-mismatch $(@D)/mmcsd_v0.c < $(CARD_DETECT); \
	fi
	cp src/shared/bootstrap.syscfg $(@D)/example.syscfg
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/makefile > $(@D)/firmware.mk
	$(MAKE) -C $(@D) -f firmware.mk $(FLAGS) \
		DEFINES_release='-DLOADER_ID=$(ID_$(notdir $*)) $(EXTRA_DEFINES)' \
		INCLUDE_release='-I.' \
		FILES_release='$(EXTRA_FILES)' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=sbl.bin sbl.bin
	$(call sign,sbl.bin,$(CFG))

test: sd
	mkdir -p $(OBJ)/host
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/rtos -Isrc/bootstrap -I../../src \
		-DHOST_UART tests/line.c src/rtos/line.c src/rtos/uart-rx.c -o $(OBJ)/host/line
	$(OBJ)/host/line
	$(CC) -std=c11 -O2 -Wall -Werror -Wno-int-to-pointer-cast -DSOC_J722S -DBUILD_WKUP_R5 \
		-DENABLE_SCICLIENT_DIRECT -Isrc/rtos -Isrc/bootstrap -I$(SA) -I$(P3) -isystem $(MCU)/source \
		tests/irq.c -o $(OBJ)/host/irq
	$(OBJ)/host/irq
	cd $(ROOT) && python3 -B -m unittest discover -s projects/netboot/tests

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
