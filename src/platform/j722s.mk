PROJECT := $(notdir $(CURDIR))
OUT := $(abspath ../../build/$(PROJECT))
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
DSP := $(MCU)/examples/hello_world/j722s-evm/c75ss0-0_freertos
TIDL := $(SDK)/c7x-mma-tidl
DSP_LIBS := $(addprefix $(TIDL)/ti_dl/lib/J722S/dsp/algo/release/,tidl_algo.lib tidl_priv.lib tidl_kernels.lib tidl_ref.lib) \
	$(addprefix $(SDK)/mmalib_11_02_00_06/lib/C7524/release/,mmalib_C7524.lib mmalib_cn_C7524.lib common_C7524.lib) \
	$(MCU)/source/drivers/dmautils/lib/dmautils.j722s.c75ss0-0.ti-c7000.release.lib
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos
DDR := $(TOOLS)/beagley-boot/k3-am67a-beagley-ddr-lp4.dtsi
DDR_REGS := $(MCU)/source/drivers/ddr/v1/soc/j722s/board_ddrReginit.h
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
CRYPTO := $(MCU)/source/networking/mbedtls_library/mbedtls
SHA := $(CRYPTO)/library/sha256.c $(CRYPTO)/library/platform_util.c
FAT := $(MCU)/source/fs/freertos_fat
FAT_LIB := $(FAT)/lib/freertos_fat.j722s.r5f.ti-arm-clang.release.lib
MODEL_INC := -I$(OBJ)/dsp -I$(CRYPTO)/include -I$(CRYPTO)/library \
	-I$(FAT)/FreeRTOS-FAT/include -I$(FAT)/config -I$(FAT)/portable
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
LIB := $(abspath ../../src)
PLATFORM := $(LIB)/platform
BOARD := $(PLATFORM)/board
MODULES := platform core core/dma media graphics plot camera display vision inference storage
LIBINC := -I$(LIB) $(addprefix -I$(LIB)/,$(MODULES))
INCS := -I$(abspath src/shared) $(LIBINC)
SHARED := $(PLATFORM)/j722s.mk components.mk $(wildcard src/shared/* $(foreach m,$(MODULES),$(LIB)/$(m)/*.h)) $(LIB)/console-uart.h $(PLATFORM)/task_Monitor.c
MEDIA := $(LIB)/media/frame.c
PLOT := $(LIB)/plot/plot.c $(LIB)/graphics/graphics.c
RASTER := $(LIB)/graphics/render.c $(LIB)/core/dma/transfer.c
DRIVERS := $(MCU)/source/drivers
VHWA := $(DRIVERS)/vhwa
TUNING := $(SDK)/imaging/sensor_drv/src/imx219/dcc_xmls/linear_10b
VISS_LIB := $(VHWA)/lib/vhwa.j722s.main-r5fss0-0.ti-arm-clang.release.lib
CSI_FLAGS := -I$(OBJ)/mcu -DFVID2_CFG_TRACE_ENABLE -DFVID2_CFG_ASSERT_ENABLE -I$(DRIVERS)/csirx/v0/soc/j722s \
	-I$(DRIVERS)/csirx/v0/hw_include \
	-I$(VHWA) -DMCU_PLUS_SDK -DVPAC3L -DVHWA_M2M_VPAC_INSTANCE=0
CSI := $(wildcard $(DRIVERS)/csirx/v0/src/*.c $(DRIVERS)/csirx/v0/hw_include/*.c \
	$(DRIVERS)/csirx/v0/soc/j722s/*.c $(DRIVERS)/fvid2/v0/*.c)
include components.mk
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin
INCS += $(if $(MCU_SRC),-DPLATFORM_MCU) $(if $(DSP_SRC),-DPLATFORM_DSP) $(PROJECT_FLAGS)
SBL_CFG ?= $(PLATFORM)/sbl.syscfg
WKUP_CFG ?= src/app/app.syscfg
MCU_CFG ?= src/mcu/mcu.syscfg
IPC_CFG ?= src/shared/ipc.syscfg
DSP_CFG ?= src/dsp/dsp.syscfg

.PHONY: all sd _image test clean
all: sd
ifneq ($(filter test,$(MAKECMDGOALS)),)
sd: test
endif
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

$(OBJ)/mcu/font.h $(OBJ)/wkup/metrics.h &: $(BOARD)/font.c $(FONT) $(STB)/stb_truetype.h Makefile
	mkdir -p $(OBJ)/mcu $(OBJ)/wkup
	$(CC) -O2 -I$(STB) $< -lm -o $(OBJ)/mcu/font
	$(OBJ)/mcu/font $(FONT) $(OBJ)/wkup/metrics.h > $(OBJ)/mcu/font.h

$(OBJ)/mcu/coverage.h: $(BOARD)/coverage.py
	mkdir -p $(@D)
	python3 $< > $@

$(OBJ)/mcu/filters.h: $(BOARD)/scaler.py $(DRIVERS)/dss/v1/hw_include/V3/csl_dssVideoPipe.c
	mkdir -p $(@D)
	python3 $^ > $@

$(OBJ)/mcu/tuning.h: $(BOARD)/csi.py $(TUNING)/IMX219_flxd_cfa.xml $(TUNING)/lut_remap_10bto16b.txt \
		$(TUNING)/lut_remap_16bto10b.txt $(TUNING)/lut_viss_fcc_gamma.txt
	mkdir -p $(@D)
	python3 $< tuning $(TUNING) $@

$(OBJ)/mcu/noise_profile.h: $(BOARD)/csi.py $(TUNING)/IMX219_viss_otf_dpc.xml $(TUNING)/IMX219_viss_nsf4.xml
	mkdir -p $(@D)
	python3 $< denoise $(TUNING) $@

$(SERVER_LIB): $(SERVER)/$(SERVER_MK) $(wildcard $(SERVER)/*.c $(SERVER)/j722s/*.c) Makefile
	$(MAKE) -C $(SERVER) -f $(SERVER_MK) $(TI_FLAGS) ENABLE_DM_TRACE=no \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

# Both schedulers and their monitors use the same 64-bit runtime counter ABI.
$(RTOS): $(KERNEL)/$(KERNEL_MK) $(PLATFORM)/FreeRTOSConfig.h Makefile
	rm -rf -- $(@D)/obj
	$(MAKE) -C $(KERNEL) -f $(KERNEL_MK) $(TI_FLAGS) CFLAGS_release='-Os $(INCS)' \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

COMMON_SRC := $(wildcard src/shared/*.c) $(PLATFORM)/task_Monitor.c
$(OBJ)/wkup/wkup.out: EXAMPLE := $(WKUP)
$(OBJ)/wkup/wkup.out: CONFIG := $(WKUP_CFG)
$(OBJ)/wkup/wkup.out: SOURCE := src/app
$(OBJ)/wkup/wkup.out: COMPONENTS := $(WKUP_SRC)
$(OBJ)/wkup/wkup.out: $(WKUP_SRC)
$(OBJ)/wkup/wkup.out: $(wildcard src/app/*) $(SERVER_LIB) $(WKUP_CFG) $(WKUP)/example.syscfg
ifneq ($(filter %/plot.c,$(WKUP_SRC) $(MCU_SRC)),)
$(OBJ)/wkup/wkup.out: $(OBJ)/wkup/metrics.h
endif
ifdef WKUP_FAT
$(OBJ)/wkup/wkup.out: $(MODEL_DEPS) $(SHA) $(MMC) $(FAT_LIB) $(BOARD)/mmc1-card-detect.patch
$(OBJ)/wkup/wkup.out: FAT_FILES := mmcsd_v0.c sha256.c platform_util.c
endif
$(OBJ)/mcu/mcu.out: EXAMPLE := $(RENDER)
$(OBJ)/mcu/mcu.out: CONFIG := $(MCU_CFG)
$(OBJ)/mcu/mcu.out: SOURCE := src/mcu
$(OBJ)/mcu/mcu.out: COMPONENTS := $(MCU_SRC)
$(OBJ)/mcu/mcu.out: $(MCU_SRC)
ifneq ($(filter %/camera.c,$(MCU_SRC)),)
$(OBJ)/mcu/mcu.out: EXTRA := $(notdir $(CSI))
$(OBJ)/mcu/mcu.out: $(CSI) $(BOARD)/csi.py $(VISS_LIB) $(OBJ)/mcu/tuning.h $(OBJ)/mcu/noise_profile.h
endif
ifneq ($(filter %/display.c,$(MCU_SRC)),)
INCS += -DPLATFORM_DSS1
$(OBJ)/mcu/mcu.out: $(OBJ)/mcu/filters.h
endif
ifneq ($(filter %/render.c,$(MCU_SRC)),)
$(OBJ)/mcu/mcu.out: $(OBJ)/mcu/font.h $(OBJ)/mcu/coverage.h $(OBJ)/wkup/metrics.h
endif
$(OBJ)/mcu/mcu.out: $(wildcard src/mcu/*) $(MCU_CFG) $(RENDER)/example.syscfg
$(OBJ)/wkup/wkup.out $(OBJ)/mcu/mcu.out: $(SHARED) $(RTOS) $(IPC_CFG) Makefile
	mkdir -p $(@D)
	sed '/^debug_log.uartLog/d' $(EXAMPLE)/example.syscfg > $(@D)/example.syscfg
	cat $(CONFIG) $(IPC_CFG) >> $(@D)/example.syscfg
	# The FreeRTOS IRQ entry switches to SVC before saving the FPU and
	# calling the VSync, IPC and UART handlers. Both SDK templates give it 256 B.
	sed 's/^__SVC_STACK_SIZE = [^;]*;/__SVC_STACK_SIZE = 4096;/' \
		$(EXAMPLE)/ti-arm-clang/linker.cmd > $(@D)/linker.cmd
	grep -q '^__SVC_STACK_SIZE = 4096;' $(@D)/linker.cmd
	cp $(SOURCE)/*.c $(COMMON_SRC) $(COMPONENTS) $(@D)/
	$(if $(FAT_FILES),cp $(SHA) $(@D)/)
	$(if $(FAT_FILES),tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c)
	$(if $(FAT_FILES),patch -s --fuzz=0 $(@D)/mmcsd_v0.c < $(BOARD)/mmc1-card-detect.patch)
	$(if $(EXTRA),python3 $(BOARD)/csi.py drivers $(DRIVERS) $(@D))
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' \
		-e '/^\s*sciclient_get_version\.c /d' -e '/^\s*hello_world\.c /d' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/kernel/freertos/lib|../freertos|g' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/drivers/device_manager/sciserver/lib|sciserver|g' \
		$(EXAMPLE)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) OUTNAME=$(@F) \
		CFLAGS_release='-O2 $(INCS) -I$(abspath $(SOURCE)) -I$(OBJ)/mcu -I$(OBJ)/wkup $(if $(EXTRA),$(CSI_FLAGS)) $(if $(FAT_FILES),$(MODEL_INC))' \
		$(if $(FAT_FILES),DEFINES_release='-DMBEDTLS_CONFIG_FILE=\"sha_config.h\"') \
		LIBS_release='$(if $(EXTRA),$(VISS_LIB)) $(if $(FAT_FILES),$(FAT_LIB))' \
		FILES_release='$(EXTRA) $(FAT_FILES) $(notdir $(COMPONENTS) $(filter-out $(SOURCE)/main.c,$(wildcard $(SOURCE)/*.c) $(COMMON_SRC)))' $(@F)

C75_DPL := $(MCU)/source/kernel/nortos/dpl/c75
$(OBJ)/dsp/dsp.out: $(wildcard src/dsp/*) $(DSP_SRC) $(SHARED) $(DSP_LIBS) $(DSP)/ti-c7000/makefile $(DSP)/ti-c7000/linker.cmd Makefile $(MODEL_DEPS) $(DSP_CFG) $(if $(DSP_FAULT_HOOK),$(C75_DPL)/c7x_module_config.c)
	mkdir -p $(@D)
	cp $(DSP_CFG) $(@D)/example.syscfg
	cp src/dsp/main.c $(filter-out $(@D)/%,$(DSP_SRC)) $(PLATFORM)/task_Monitor.c $(@D)/
ifdef DSP_FAULT_HOOK
	sed -e 's/Exception_enablePrint = 1/Exception_enablePrint = 0/' \
		-e '/volatile int loop = 1;/i\    extern void $(DSP_FAULT_HOOK)(void); $(DSP_FAULT_HOOK)();' \
		$(C75_DPL)/c7x_module_config.c > $(@D)/c7x_module_config.c
	test "$$(grep -c '$(DSP_FAULT_HOOK)();' $(@D)/c7x_module_config.c)" = 2
endif
	sed -e '/^--args /d' -e '/\.stack /s/ALIGN(0x2000)/ALIGN(0x20000)/' \
		$(DSP)/ti-c7000/linker.cmd > $(@D)/linker.cmd
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' -e '/^\s*hello_world\.c /d' \
		-e '/--disable_inlining/d' $(DSP)/ti-c7000/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) CGT_TI_C7000_PATH=$(TOOLS)/ti-cgt-c7000_5.0.0.LTS \
		OUTNAME=$(@F) FILES_release='$(notdir $(DSP_SRC)) task_Monitor.c $(if $(DSP_FAULT_HOOK),c7x_module_config.c)' \
		CFLAGS_release='--c11 --opt_level=3 --symdebug:dwarf -Dxdc_target_name__=C71 -DBUILD_C75X \
		-I$(abspath src/dsp) $(INCS) -I$(C75_DPL) -I$(SDK)/ivision -I$(TIDL)/arm-tidl/rt/inc' \
		LIBS_release='$(DSP_LIBS)' $(@F)

$(OBJ)/sbl/sbl.bin: $(PLATFORM)/sbl.c $(SBL_CFG) $(SHARED) $(SBL_DEPS) \
		$(BOARD)/board-ddr.py $(BOARD)/mmc1-card-detect.patch $(DDR) $(DDR_REGS) $(MMC) $(SBL)/example.syscfg Makefile
	mkdir -p $(@D)
	cat $(SBL)/example.syscfg $(SBL_CFG) > $(@D)/example.syscfg
	python3 $(BOARD)/board-ddr.py $(DDR) $(DDR_REGS) > $(@D)/board-ddr.h
	cp $(SBL)/ti-arm-clang/linker.cmd $(@D)/
	cp $< $(@D)/main.c
	echo '#define PROJECT_NAME "$(PROJECT)"' > $(@D)/project_name.h
	tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < $(BOARD)/mmc1-card-detect.patch
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/ti-arm-clang/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) CFLAGS_release='-Os $(INCS)' \
		FILES_release=mmcsd_v0.c OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(OBJ)/sbl/tiboot3.bin: $(OBJ)/sbl/sbl.bin $(BOARD)/csi.py $(BOARDCFG)/boardcfg_blob.bin $(BOARDCFG)/boardcfg_sbldata_blob.bin \
		$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin $(SIGN)/rom_image_gen.py $(KEY)
	python3 $(BOARD)/csi.py provision $(BOARDCFG) $(@D)
	cd $(@D) && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin camera.bin --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(KEY) --rom-image $@
	openssl x509 -inform DER -in $@ -noout

ifneq ($(MAKECMDGOALS),clean)
include $(MCU)/imports.mak
endif

$(OBJ)/wkup/wkup.rprc: $(BOARD)/csi.py $(BOARDCFG)/boardcfg_sbldata_blob.bin
$(OBJ)/%.rprc: $(OBJ)/%.out $(MCU)/imports.mak $(BOOT)/out2rprc/elf2rprc.js Makefile
	$(NODE) $(BOOT)/out2rprc/elf2rprc.js $< "$(SW_VERSION)" $@
	$(if $(filter wkup.rprc,$(@F)),python3 $(BOARD)/csi.py provision $(BOARDCFG) $@)
	test -s $@

CORES := wkup/wkup.rprc@1 $(if $(MCU_SRC),mcu/mcu.rprc@0) $(if $(DSP_SRC),dsp/dsp.rprc@3)
$(OBJ)/app: $(addprefix $(OBJ)/,$(foreach c,$(CORES),$(firstword $(subst @, ,$(c))))) $(BOARD)/check-rprc.py Makefile
	python3 $(BOARD)/check-rprc.py "$(SW_VERSION)" $(filter %.rprc,$^)
	cd $(OBJ) && $(NODE) $(BOOT)/multicoreImageGen/multicoreImageGen.js --devID 55 \
		--out app.multicore $(CORES)
	cd $(OBJ) && python3 $(SIGN)/appimage_x509_cert_gen.py --bin app.multicore --authtype 2 \
		--loadaddr C2000000 --key $(KEY) --keyversion 1.5 --output $@
	openssl x509 -inform DER -in $@ -noout

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
