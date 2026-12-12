.DELETE_ON_ERROR:
OUT := $(abspath ../../build/r5-freertos-dsp)
OBJ := $(OUT)/work/obj
SD := $(OUT)/sd
TOOLS := $(abspath ../../sdk)
MCU := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10/mcu_plus_sdk_j722s_11_02_00_18
SYSCFG := $(TOOLS)/sysconfig_1.26.2
TI_FLAGS := MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) SYSCFG_PATH=$(SYSCFG) \
	CGT_TI_ARM_CLANG_PATH=$(TOOLS)/ti-cgt-armllvm_4.0.4.LTS \
	CGT_TI_C7000_PATH=$(TOOLS)/ti-cgt-c7000_5.0.0.LTS PROFILE=release
BOOT_TOOLS := $(MCU)/tools/boot
SIGN := $(BOOT_TOOLS)/signing
KEY := $(SIGN)/app_degenerateKey.pem
DM := $(MCU)/tools/sysfw/sciserver_binary/j722s/sciclient_get_version.release.rprc
HELLO := $(MCU)/examples/hello_world/j722s-evm
R5 := $(HELLO)/mcu-r5fss0-0_freertos
C75 := $(HELLO)/c75ss0-0_freertos
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos
DDR := $(TOOLS)/beagley-boot/k3-am67a-beagley-ddr-lp4.dtsi
DDR_DRIVER := $(MCU)/source/drivers/ddr/v1/ddr.c
DDR_REGS := $(MCU)/source/drivers/ddr/v1/soc/j722s/board_ddrReginit.h
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
FW := $(MCU)/source/drivers/sciclient/soc/j722s
BOARDCFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s
NODE := $(SYSCFG)/nodejs/node
R5_ELF := $(OBJ)/mcu/mcu.out
DSP_ELF := $(OBJ)/dsp/dsp.out
SBL_BIN := $(OBJ)/sbl/sbl.bin
MAILBOX := src/shared/mailbox.h
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

.DEFAULT_GOAL := sd
.PHONY: all sd _image clean
all: sd
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app pack-sd.sh
	bash pack-sd.sh "$(SD)" "$(OBJ)" "$(TOOLS)"

# Reuse TI's core-specific startup, linker scripts, library order and SysConfig
# generation. All generated files and objects stay in this project's output tree.
$(R5_ELF): src/mcu/main.c $(MAILBOX) src/mcu/mcu.syscfg $(R5)/main.c $(R5)/example.syscfg $(R5)/ti-arm-clang/linker.cmd $(R5)/ti-arm-clang/makefile Makefile
	mkdir -p $(@D)
	cat $(R5)/example.syscfg src/mcu/mcu.syscfg > $(@D)/example.syscfg
	cp $(R5)/main.c $(R5)/ti-arm-clang/linker.cmd $(MAILBOX) $(@D)/
	cp $< $(@D)/hello_world.c
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(R5)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -C $(@D) -f firmware.mk $(TI_FLAGS) OUTNAME=$(@F) $(@F)

$(DSP_ELF): src/dsp/main.c $(MAILBOX) src/dsp/dsp.syscfg $(C75)/main.c $(C75)/example.syscfg $(C75)/ti-c7000/linker.cmd $(C75)/ti-c7000/makefile Makefile
	mkdir -p $(@D)
	cat $(C75)/example.syscfg src/dsp/dsp.syscfg > $(@D)/example.syscfg
	cp $(C75)/main.c $(C75)/ti-c7000/linker.cmd $(MAILBOX) $(@D)/
	cp $< $(@D)/hello_world.c
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(C75)/ti-c7000/makefile > $(@D)/firmware.mk
	$(MAKE) -C $(@D) -f firmware.mk $(TI_FLAGS) OUTNAME=$(@F) \
		CFLAGS_release='--c99 --symdebug:dwarf -Dxdc_target_name__=C71 --opt_level=3 -DBUILD_C75X' $(@F)

$(SBL_BIN): src/sbl/main.c $(MAILBOX) src/sbl/sbl.syscfg board/board-ddr.py board/mmc1-card-detect.patch \
		board/ddr-clock-error.patch $(DDR_DRIVER) $(DDR) $(DDR_REGS) $(MMC) \
		$(SBL)/example.syscfg $(SBL)/ti-arm-clang/makefile $(SBL)/ti-arm-clang/linker.cmd Makefile
	mkdir -p $(@D)
	cat $(SBL)/example.syscfg src/sbl/sbl.syscfg > $(@D)/example.syscfg
	python3 board/board-ddr.py $(DDR) $(DDR_REGS) > $(@D)/board-ddr.h
	cp $(SBL)/ti-arm-clang/linker.cmd $(MAILBOX) $(@D)/
	cp $< $(@D)/main.c
	tr -d '\r' < $(DDR_DRIVER) > $(@D)/ddr.c
	patch -s --fuzz=0 $(@D)/ddr.c < board/ddr-clock-error.patch
	tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < board/mmc1-card-detect.patch
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/ti-arm-clang/makefile > $(@D)/firmware.mk
	# Route only SysConfig's DDR call through our early UART and DDR checks.
	$(MAKE) -C $(@D) -f firmware.mk $(TI_FLAGS) --eval='ti_drivers_config.obj: private DEFINES += -DDDR_init=Sbl_initDDR' \
		FILES_release='ddr.c mmcsd_v0.c' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(OBJ)/sbl/tiboot3.bin: $(SBL_BIN) $(BOARDCFG)/boardcfg_blob.bin $(BOARDCFG)/boardcfg_sbldata_blob.bin \
		$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin $(SIGN)/rom_image_gen.py $(KEY)
	cd $(OBJ)/sbl && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin $< --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob $(BOARDCFG)/boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob $(BOARDCFG)/boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(KEY) --rom-image $@
	openssl x509 -inform DER -in $@ -noout

$(OBJ)/mcu/mcu.rprc: $(R5_ELF)
	$(NODE) $(BOOT_TOOLS)/out2rprc/elf2rprc.js $< 0 $@
	test -s $@

$(OBJ)/dsp/dsp.rprc: $(DSP_ELF)
	$(NODE) $(BOOT_TOOLS)/out2rprc/elf2rprc.js $< 0 $@
	test -s $@

$(OBJ)/app: $(OBJ)/mcu/mcu.rprc $(OBJ)/dsp/dsp.rprc $(DM) Makefile
	cd $(OBJ) && $(NODE) $(BOOT_TOOLS)/multicoreImageGen/multicoreImageGen.js --devID 55 \
		--out app.multicore mcu/mcu.rprc@0 $(DM)@1 dsp/dsp.rprc@3
	cd $(OBJ) && python3 $(SIGN)/appimage_x509_cert_gen.py --bin app.multicore --authtype 0 \
		--loadaddr C2000000 --key $(KEY) --keyversion 1.5 --output $@
	openssl x509 -inform DER -in $@ -noout

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
