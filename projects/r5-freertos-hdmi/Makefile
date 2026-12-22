.DELETE_ON_ERROR:
.DEFAULT_GOAL := sd
OUT := $(abspath ../../build/r5-freertos-hdmi)
OBJ := $(OUT)/work/obj
TOOLS := $(abspath ../../sdk)
SDK := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10
MCU := $(SDK)/mcu_plus_sdk_j722s_11_02_00_18
SYSCFG := $(TOOLS)/sysconfig_1.26.2
TI_FLAGS := MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) SYSCFG_PATH=$(SYSCFG) \
	CGT_TI_ARM_CLANG_PATH=$(TOOLS)/ti-cgt-armllvm_4.0.4.LTS PROFILE=release
BOOT := $(MCU)/tools/boot
SIGN := $(BOOT)/signing
KEY := $(SIGN)/app_degenerateKey.pem
NODE := $(SYSCFG)/nodejs/node
WKUP := $(MCU)/examples/drivers/sciclient/sciclient_get_version/j722s-evm/wkup-r5fss0-0_freertos
RENDER := $(MCU)/examples/hello_world/j722s-evm/mcu-r5fss0-0_freertos
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos
DDR := $(TOOLS)/beagley-boot/k3-am67a-beagley-ddr-lp4.dtsi
DDR_REGS := $(MCU)/source/drivers/ddr/v1/soc/j722s/board_ddrReginit.h
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
FW := $(MCU)/source/drivers/sciclient/soc/j722s
BOARDCFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s
SERVER := $(MCU)/source/drivers/device_manager/sciserver
SERVER_MK := makefile.j722s.wkup-r5f.ti-arm-clang
SERVER_LIB := $(OBJ)/wkup/sciserver/sciserver.j722s.wkup-r5f.ti-arm-clang.release.lib
KERNEL := $(MCU)/source/kernel/freertos
KERNEL_MK := makefile.j722s.r5f.ti-arm-clang
RTOS := $(OBJ)/freertos/freertos.j722s.r5f.ti-arm-clang.release.lib
FONT := $(SDK)/psdk_rtos/docs/user_guide/_static/fonts/Lato-Regular.ttf
STB := $(SDK)/SRVDEPS/include/stb
INCS := -I$(abspath src/shared) -I$(abspath ../../src)
SHARED := $(wildcard src/shared/*) ../../src/console-uart.h
DRIVERS := $(MCU)/source/drivers
VHWA := $(DRIVERS)/vhwa
TUNING := $(SDK)/imaging/sensor_drv/src/imx219/dcc_xmls/linear_10b
VISS_LIB := $(VHWA)/lib/vhwa.j722s.main-r5fss0-0.ti-arm-clang.release.lib
CSI_FLAGS := -I$(OBJ)/mcu -DFVID2_CFG_TRACE_ENABLE -DFVID2_CFG_ASSERT_ENABLE -I$(DRIVERS)/csirx/v0/soc/j722s \
	-I$(DRIVERS)/csirx/v0/hw_include \
	-I$(VHWA) -DMCU_PLUS_SDK -DVPAC3L -DVHWA_M2M_VPAC_INSTANCE=0
CSI := $(wildcard $(DRIVERS)/csirx/v0/src/*.c $(DRIVERS)/csirx/v0/hw_include/*.c \
	$(DRIVERS)/csirx/v0/soc/j722s/*.c $(DRIVERS)/fvid2/v0/*.c)
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

.PHONY: all sd _image test clean
all: sd
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app pack-sd.sh
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(TOOLS)"

$(OBJ)/mcu/font.h $(OBJ)/wkup/metrics.h &: board/font.c $(FONT) $(STB)/stb_truetype.h Makefile
	mkdir -p $(OBJ)/mcu $(OBJ)/wkup
	$(CC) -O2 -I$(STB) $< -lm -o $(OBJ)/mcu/font
	$(OBJ)/mcu/font $(FONT) $(OBJ)/wkup/metrics.h > $(OBJ)/mcu/font.h

$(OBJ)/mcu/coverage.h: board/coverage.py
	mkdir -p $(@D)
	python3 $< > $@

$(OBJ)/mcu/filters.h: board/scaler.py $(DRIVERS)/dss/v1/hw_include/V3/csl_dssVideoPipe.c
	mkdir -p $(@D)
	python3 $^ > $@

$(OBJ)/mcu/tuning.h: board/csi.py $(TUNING)/IMX219_flxd_cfa.xml $(TUNING)/lut_remap_10bto16b.txt \
		$(TUNING)/lut_remap_16bto10b.txt $(TUNING)/lut_viss_fcc_gamma.txt
	mkdir -p $(@D)
	python3 $< tuning $(TUNING) $@

$(OBJ)/mcu/noise_profile.h: board/csi.py $(TUNING)/IMX219_viss_otf_dpc.xml $(TUNING)/IMX219_viss_nsf4.xml
	mkdir -p $(@D)
	python3 $< denoise $(TUNING) $@

test: $(OBJ)/mcu/font.h $(OBJ)/wkup/metrics.h $(OBJ)/mcu/coverage.h $(OBJ)/mcu/filters.h $(OBJ)/mcu/noise_profile.h
	mkdir -p $(OBJ)/host
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DSOC_J722S -DBUILD_MCU_R5 -isystem $(MCU)/source \
		-Isrc/shared -Isrc/app -Isrc/mcu tests/control.c src/app/command.c src/mcu/clocks.c -o $(OBJ)/host/control
	$(OBJ)/host/control
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu tests/present.c -o $(OBJ)/host/present
	$(OBJ)/host/present
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -isystem $(MCU)/source \
		-Isrc/shared -Isrc/mcu -I$(OBJ)/mcu tests/scaler.c -o $(OBJ)/host/scaler
	$(OBJ)/host/scaler
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -I$(OBJ)/mcu \
		tests/meter.c src/shared/frame.c -lm -o $(OBJ)/host/meter
	$(OBJ)/host/meter
	$(CC) -std=c11 -fgnu89-inline -O2 -Wall -Wextra -Werror -DSOC_J722S -DBUILD_MCU_R5 \
		-DMCU_PLUS_SDK -DVPAC3L -DVHWA_M2M_VPAC_INSTANCE=0 -isystem $(MCU)/source -isystem $(VHWA) \
		-Isrc/shared -Isrc/mcu -I$(OBJ)/mcu tests/viss.c -o $(OBJ)/host/viss
	$(OBJ)/host/viss
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/frames.c src/shared/frame.c src/mcu/render.c src/app/graphics.c \
		src/app/scenes.c src/app/plot.c src/app/rgb.c src/app/cpu.c -lm -o $(OBJ)/host/frames
	$(OBJ)/host/frames
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/dashboard.c src/shared/frame.c src/mcu/render.c src/app/graphics.c \
		src/app/scenes.c src/app/plot.c src/app/rgb.c src/app/cpu.c -lm -o $(OBJ)/host/dashboard
	$(OBJ)/host/dashboard $(OUT)/work/camera.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/plot.c src/mcu/render.c src/app/demo.c src/app/graphics.c src/app/plot.c src/shared/frame.c -lm -o $(OBJ)/host/plot
	$(OBJ)/host/plot $(OUT)/work/plot.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/raster.c tests/reference.c src/mcu/render.c src/app/demo.c \
		src/app/graphics.c src/app/plot.c src/shared/frame.c -lm -o $(OBJ)/host/raster
	$(OBJ)/host/raster $(OUT)/work/difference.pgm

$(SERVER_LIB): $(SERVER)/$(SERVER_MK) $(wildcard $(SERVER)/*.c $(SERVER)/j722s/*.c) Makefile
	$(MAKE) -C $(SERVER) -f $(SERVER_MK) $(TI_FLAGS) ENABLE_DM_TRACE=no \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

# Both schedulers and their monitors use the same 64-bit runtime counter ABI.
$(RTOS): $(KERNEL)/$(KERNEL_MK) src/shared/FreeRTOSConfig.h Makefile
	rm -rf -- $(@D)/obj
	$(MAKE) -C $(KERNEL) -f $(KERNEL_MK) $(TI_FLAGS) CFLAGS_release='-Os $(INCS)' \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

$(OBJ)/wkup/wkup.out: EXAMPLE := $(WKUP)
$(OBJ)/wkup/wkup.out: SOURCE := src/app
$(OBJ)/wkup/wkup.out: $(wildcard src/app/*) $(SERVER_LIB) $(OBJ)/wkup/metrics.h $(WKUP)/example.syscfg
$(OBJ)/mcu/mcu.out: EXAMPLE := $(RENDER)
$(OBJ)/mcu/mcu.out: SOURCE := src/mcu
$(OBJ)/mcu/mcu.out: EXTRA := $(notdir $(CSI))
$(OBJ)/mcu/mcu.out: $(CSI) board/csi.py $(VISS_LIB) $(OBJ)/mcu/tuning.h $(OBJ)/mcu/filters.h $(OBJ)/mcu/noise_profile.h
$(OBJ)/mcu/mcu.out: $(wildcard src/mcu/*) $(OBJ)/mcu/font.h $(OBJ)/mcu/coverage.h $(RENDER)/example.syscfg
$(OBJ)/wkup/wkup.out $(OBJ)/mcu/mcu.out: $(SHARED) $(RTOS) Makefile
	mkdir -p $(@D)
	sed '/^debug_log.uartLog/d' $(EXAMPLE)/example.syscfg > $(@D)/example.syscfg
	cat $(SOURCE)/*.syscfg src/shared/ipc.syscfg >> $(@D)/example.syscfg
	# The FreeRTOS IRQ entry switches to SVC before saving the FPU and
	# calling the VSync, IPC and UART handlers. Both SDK templates give it 256 B.
	sed 's/^__SVC_STACK_SIZE = [^;]*;/__SVC_STACK_SIZE = 4096;/' \
		$(EXAMPLE)/ti-arm-clang/linker.cmd > $(@D)/linker.cmd
	grep -q '^__SVC_STACK_SIZE = 4096;' $(@D)/linker.cmd
	cp $(SOURCE)/*.c src/shared/*.c $(@D)/
	$(if $(EXTRA),python3 board/csi.py drivers $(DRIVERS) $(@D))
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' \
		-e '/^\s*sciclient_get_version\.c /d' -e '/^\s*hello_world\.c /d' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/kernel/freertos/lib|../freertos|g' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/drivers/device_manager/sciserver/lib|sciserver|g' \
		$(EXAMPLE)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) OUTNAME=$(@F) \
		CFLAGS_release='-O2 $(INCS) -I$(abspath $(SOURCE)) $(if $(EXTRA),$(CSI_FLAGS))' \
		LIBS_release='$(if $(EXTRA),$(VISS_LIB))' \
		FILES_release='$(EXTRA) $(notdir $(filter-out $(SOURCE)/main.c,$(wildcard $(SOURCE)/*.c src/shared/*.c)))' $(@F)

$(OBJ)/sbl/sbl.bin: src/sbl/main.c src/sbl/sbl.syscfg $(SHARED) \
		board/board-ddr.py board/mmc1-card-detect.patch $(DDR) $(DDR_REGS) $(MMC) $(SBL)/example.syscfg Makefile
	mkdir -p $(@D)
	cat $(SBL)/example.syscfg src/sbl/sbl.syscfg > $(@D)/example.syscfg
	python3 board/board-ddr.py $(DDR) $(DDR_REGS) > $(@D)/board-ddr.h
	cp $(SBL)/ti-arm-clang/linker.cmd $< $(@D)/
	tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < board/mmc1-card-detect.patch
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) CFLAGS_release='-Os $(INCS)' \
		FILES_release=mmcsd_v0.c OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(OBJ)/sbl/tiboot3.bin: $(OBJ)/sbl/sbl.bin board/csi.py $(BOARDCFG)/boardcfg_blob.bin $(BOARDCFG)/boardcfg_sbldata_blob.bin \
		$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin $(SIGN)/rom_image_gen.py $(KEY)
	python3 board/csi.py provision $(BOARDCFG) $(@D)
	cd $(@D) && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin camera.bin --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(KEY) --rom-image $@
	openssl x509 -inform DER -in $@ -noout

ifneq ($(MAKECMDGOALS),clean)
include $(MCU)/imports.mak
endif

$(OBJ)/wkup/wkup.rprc: board/csi.py $(BOARDCFG)/boardcfg_sbldata_blob.bin
$(OBJ)/%.rprc: $(OBJ)/%.out $(MCU)/imports.mak $(BOOT)/out2rprc/elf2rprc.js Makefile
	$(NODE) $(BOOT)/out2rprc/elf2rprc.js $< "$(SW_VERSION)" $@
	$(if $(filter wkup.rprc,$(@F)),python3 board/csi.py provision $(BOARDCFG) $@)
	test -s $@

$(OBJ)/app: $(OBJ)/wkup/wkup.rprc $(OBJ)/mcu/mcu.rprc board/check-rprc.py Makefile
	python3 board/check-rprc.py "$(SW_VERSION)" $(filter %.rprc,$^)
	cd $(OBJ) && $(NODE) $(BOOT)/multicoreImageGen/multicoreImageGen.js --devID 55 \
		--out app.multicore wkup/wkup.rprc@1 mcu/mcu.rprc@0
	cd $(OBJ) && python3 $(SIGN)/appimage_x509_cert_gen.py --bin app.multicore --authtype 2 \
		--loadaddr C2000000 --key $(KEY) --keyversion 1.5 --output $@
	openssl x509 -inform DER -in $@ -noout

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
