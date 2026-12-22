.DELETE_ON_ERROR:
OUT := $(abspath ../../build/r5-freertos-dsp)
OBJ := $(OUT)/work/obj
TOOLS := $(abspath ../../sdk)
MCU := $(TOOLS)/ti-processor-sdk-rtos-j722s-evm-11_02_00_10/mcu_plus_sdk_j722s_11_02_00_18
SYSCFG := $(TOOLS)/sysconfig_1.26.2
TI_FLAGS := MCU_PLUS_SDK_PATH=$(MCU) TOOLS_PATH=$(TOOLS) SYSCFG_PATH=$(SYSCFG) \
	CGT_TI_ARM_CLANG_PATH=$(TOOLS)/ti-cgt-armllvm_4.0.4.LTS \
	CGT_TI_C7000_PATH=$(TOOLS)/ti-cgt-c7000_5.0.0.LTS PROFILE=release
BOOT_TOOLS := $(MCU)/tools/boot
SIGN := $(BOOT_TOOLS)/signing
KEY := $(SIGN)/app_degenerateKey.pem
R5 := $(MCU)/examples/drivers/sciclient/sciclient_get_version/j722s-evm/wkup-r5fss0-0_freertos
SERVER := $(MCU)/source/drivers/device_manager/sciserver
SERVER_MK := makefile.j722s.wkup-r5f.ti-arm-clang
C75 := $(MCU)/examples/hello_world/j722s-evm/c75ss0-0_freertos
SBL := $(MCU)/examples/drivers/boot/sbl_sd/j722s-evm/wkup-r5fss0-0_nortos
DDR := $(TOOLS)/beagley-boot/k3-am67a-beagley-ddr-lp4.dtsi
DDR_DRIVER := $(MCU)/source/drivers/ddr/v1/ddr.c
DDR_REGS := $(MCU)/source/drivers/ddr/v1/soc/j722s/board_ddrReginit.h
MMC := $(MCU)/source/drivers/mmcsd/v0/mmcsd_v0.c
UART := $(MCU)/source/drivers/uart/v0/uart_v0.c
RPRC := $(MCU)/source/drivers/bootloader/bootloader_rprc.c
FW := $(MCU)/source/drivers/sciclient/soc/j722s
BOARDCFG := $(MCU)/source/drivers/sciclient/sciclient_default_boardcfg/j722s
NODE := $(SYSCFG)/nodejs/node
R5_ELF := $(OBJ)/wkup/wkup.out
KERNEL := $(MCU)/source/kernel/freertos
R5_LIB := $(OBJ)/wkup/freertos/freertos.j722s.r5f.ti-arm-clang.release.lib
DSP_LIB := $(OBJ)/dsp/freertos/freertos.j722s.c75x.ti-c7000.release.lib
SERVER_LIB := $(OBJ)/wkup/sciserver/sciserver.j722s.wkup-r5f.ti-arm-clang.release.lib
SMALL_PRINTF := -DPRINTF_DISABLE_SUPPORT_FLOAT -DPRINTF_DISABLE_SUPPORT_EXPONENTIAL
R5_CFLAGS := -Oz -I$(abspath src/app) -I$(abspath src/shared)
DSP_CFLAGS := --c99 -Dxdc_target_name__=C71 --opt_level=3 --opt_for_speed=0 -DBUILD_C75X \
	-I$(abspath src/dsp) -I$(abspath src/shared)
R5_RTOS := src/app/application.h src/app/rtosprint.h src/app/task_Monitor.h src/app/task_Monitor.c \
	src/app/boot_profile.h src/app/boot_profile.c \
	src/app/task_Uart.h src/app/task_Uart.c src/app/hardware.c src/app/hardware.h
DSP_ELF := $(OBJ)/dsp/dsp.out
SBL_BIN := $(OBJ)/sbl/sbl.bin
SD_MHZ ?= auto
APP_SHARED := src/shared/mailbox.h src/shared/gtc_time.h src/shared/dsp_notify.h src/shared/tickless.c
R5_SHARED := src/shared/mailbox.h src/shared/gtc_time.h src/shared/console.c src/shared/console.h ../../src/console-uart.h
# Only redirect SysConfig's putchar_ hook. DebugP still serializes complete reports.
CONSOLE_FLAGS := --eval='ti_dpl_config.obj: firmware.mk' \
	--eval='ti_dpl_config.obj: private DEFINES += -DDebugP_uartLogWriterPutChar=consolePutChar'
export PATH := $(PATH):$(TOOLS)/mtools/usr/bin

.DEFAULT_GOAL := sd
.PHONY: all sd _image clean
all: sd
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app pack-sd.sh
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(TOOLS)"

# TI's archive omits the tickless scheduler paths. Use the same configuration
# for the kernel, DPL and application, with all outputs outside the SDK.
$(R5_LIB): KERNEL_MK := makefile.j722s.r5f.ti-arm-clang
$(R5_LIB): KERNEL_FLAGS := CFLAGS_release='$(R5_CFLAGS) $(SMALL_PRINTF)'
$(R5_LIB): $(KERNEL)/makefile.j722s.r5f.ti-arm-clang $(KERNEL)/config/j722s/r5f/FreeRTOSConfig.h src/app/FreeRTOSConfig.h
$(DSP_LIB): KERNEL_MK := makefile.j722s.c75x.ti-c7000
# C75's idle hook is strong. Keep it out of the scheduler's path; the
# project hook handles short sleeps and the port handles longer sleeps.
$(DSP_LIB): KERNEL_FLAGS := CFLAGS_release='$(DSP_CFLAGS) $(SMALL_PRINTF) --symdebug:none' \
	--eval='vpath CycleCounterP_c75.c $(dir $(DSP_LIB))' \
	--eval='MmuP_c75.obj: private CFLAGS += --opt_for_speed=5' \
	--eval='port.obj: private DEFINES += -DvApplicationIdleHook=tiPeriodicIdleHook'
$(dir $(DSP_LIB))CycleCounterP_c75.c: $(KERNEL)/../nortos/dpl/c75/CycleCounterP_c75.c Makefile
	mkdir -p $(@D)
	# Runtime accounting uses the GTC. Drop TI's unused million-NOP TSC calibration.
	sed 's/^#define C7X_ENABLE_TSC_CALIBRATION (1)/#define C7X_ENABLE_TSC_CALIBRATION (0)/' $< > $@
	grep -q '^#define C7X_ENABLE_TSC_CALIBRATION (0)' $@
$(DSP_LIB): $(KERNEL)/makefile.j722s.c75x.ti-c7000 $(KERNEL)/config/j722s/c75x/FreeRTOSConfig.h src/dsp/FreeRTOSConfig.h $(dir $(DSP_LIB))CycleCounterP_c75.c
$(R5_LIB) $(DSP_LIB): $(KERNEL)/FreeRTOS-Kernel/tasks.c $(KERNEL)/dpl/common/ClockP_freertos.c \
		src/shared/freertos_tasks_c_additions.h src/shared/tickless.h board/clockp-tickless.patch Makefile
	mkdir -p $(@D)
	tr -d '\r' < $(KERNEL)/dpl/common/ClockP_freertos.c > $(@D)/ClockP_freertos.c
	patch -s --fuzz=0 $(@D)/ClockP_freertos.c < board/clockp-tickless.patch
	# SDK makefiles do not track flag changes in their dependency files.
	rm -rf -- $(@D)/obj
	rm -f $@
	$(MAKE) -C $(KERNEL) -f $(KERNEL_MK) $(TI_FLAGS) $(KERNEL_FLAGS) \
		--eval='vpath ClockP_freertos.c $(@D)' OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

$(SERVER_LIB): $(SERVER)/$(SERVER_MK) $(wildcard $(SERVER)/*.c $(SERVER)/j722s/*.c) Makefile
	$(MAKE) -C $(SERVER) -f $(SERVER_MK) $(TI_FLAGS) ENABLE_DM_TRACE=no \
		OBJDIR=$(@D)/obj/ LIBDIR=$(@D) all

# The outer targets handle incremental builds. Force the nested SDK recipes
# to pick up changed compiler flags even for unchanged SysConfig outputs.
$(OBJ)/wkup/uart_v0.c $(OBJ)/sbl/uart_v0.c: $(UART) board/uart-tx-ring.patch
	mkdir -p $(@D)
	tr -d '\r' < $< > $@
	patch -s --fuzz=0 $@ < board/uart-tx-ring.patch

$(R5_ELF): src/app/main.c src/app/startup.c $(R5_LIB) $(SERVER_LIB) $(R5_RTOS) $(R5_SHARED) $(APP_SHARED) \
		$(OBJ)/wkup/uart_v0.c src/app/app.syscfg $(R5)/example.syscfg $(R5)/ti-arm-clang/linker.cmd $(R5)/ti-arm-clang/makefile Makefile
	mkdir -p $(@D)
	cat $(R5)/example.syscfg src/app/app.syscfg > $(@D)/example.syscfg
	cp $(R5)/ti-arm-clang/linker.cmd $(sort $(R5_SHARED) $(APP_SHARED)) $(R5_RTOS) $(@D)/
	cp src/app/startup.c $(@D)/main.c
	cp $< $(@D)/application.c
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' \
		-e 's|sciclient_get_version\.c|application.c|g' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/kernel/freertos/lib|freertos|g' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/drivers/device_manager/sciserver/lib|sciserver|g' \
		$(R5)/ti-arm-clang/makefile > $(@D)/firmware.mk
	# This forced rebuild must not import stale absolute header paths from TI's .d files.
	$(MAKE) -B -C $(@D) -f firmware.mk DEPS= $(TI_FLAGS) $(CONSOLE_FLAGS) CFLAGS_release='$(R5_CFLAGS)' \
		FILES_release='uart_v0.c console.c tickless.c $(notdir $(filter %.c,$(R5_RTOS)))' OUTNAME=$(@F) $(@F)

$(DSP_ELF): src/dsp/main.c $(DSP_LIB) $(APP_SHARED) src/dsp/dsp.syscfg $(C75)/main.c $(C75)/ti-c7000/linker.cmd $(C75)/ti-c7000/makefile Makefile
	mkdir -p $(@D)
	cp src/dsp/dsp.syscfg $(@D)/example.syscfg
	cp $(C75)/main.c $(APP_SHARED) $(@D)/
	# No simulator arguments. Zero the task stacks, heap and BSS in local L2.
	sed -e '/^--args /d' -e '/^[[:space:]]*\.bss[[:space:]]/s/C7X_DDR_SPACE/L2SRAM/' \
		$(C75)/ti-c7000/linker.cmd > $(@D)/linker.cmd
	grep -Eq '^[[:space:]]*\.bss[[:space:]]+> *L2SRAM' $(@D)/linker.cmd
	cp $< $(@D)/hello_world.c
	sed -e 's|\.\./example\.syscfg|example.syscfg|g' \
		-e 's|$${MCU_PLUS_SDK_PATH}/source/kernel/freertos/lib|freertos|g' \
		$(C75)/ti-c7000/makefile > $(@D)/firmware.mk
	$(MAKE) -B -C $(@D) -f firmware.mk $(TI_FLAGS) OUTNAME=$(@F) \
		FILES_release='tickless.c' CFLAGS_release='$(DSP_CFLAGS) --symdebug:dwarf' $(@F)

.PHONY: check-speed
$(OBJ)/sbl/sd_speed.h: check-speed
	@mkdir -p $(@D)
	@case "$(SD_MHZ)" in auto|25|50|100|200) ;; *) echo "Unsupported SD_MHZ"; exit 1;; esac
	@printf '#define SD_MAX_MHZ %sU\n#define SD_ROM_HANDOFF %s\n' \
		$(if $(filter auto,$(SD_MHZ)),200 1,$(SD_MHZ) 0) > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

$(OBJ)/sbl/app_cert.h: $(OBJ)/app board/app-cert.py
	mkdir -p $(@D)
	python3 board/app-cert.py $< > $@

$(SBL_BIN): src/sbl/main.c $(R5_SHARED) $(OBJ)/sbl/uart_v0.c ../../src/sd_high_speed.inc ../../src/sd_high_speed.h \
		src/sbl/sd_rom.inc src/sbl/sd_boot.h src/sbl/fat_extent.h $(OBJ)/sbl/sd_speed.h \
		$(RPRC) board/profile-auth.patch $(OBJ)/sbl/app_cert.h \
		src/sbl/sbl.syscfg board/board-ddr.py board/mmc1-card-detect.patch board/sd-startup.patch \
		board/ddr-clock-error.patch $(DDR_DRIVER) $(DDR) $(DDR_REGS) $(MMC) \
		$(SBL)/example.syscfg $(SBL)/ti-arm-clang/makefile $(SBL)/ti-arm-clang/linker.cmd Makefile
	mkdir -p $(@D)
	cat $(SBL)/example.syscfg src/sbl/sbl.syscfg > $(@D)/example.syscfg
	python3 board/board-ddr.py $(DDR) $(DDR_REGS) > $(@D)/board-ddr.h
	cp $(SBL)/ti-arm-clang/linker.cmd $(R5_SHARED) ../../src/sd_high_speed.h src/sbl/sd_boot.h src/sbl/fat_extent.h $(@D)/
	cp $< $(@D)/main.c
	tr -d '\r' < $(RPRC) > $(@D)/bootloader_rprc.c
	patch -s --fuzz=0 $(@D)/bootloader_rprc.c < board/profile-auth.patch
	tr -d '\r' < $(DDR_DRIVER) > $(@D)/ddr.c
	patch -s --fuzz=0 $(@D)/ddr.c < board/ddr-clock-error.patch
	tr -d '\r' < $(MMC) > $(@D)/mmcsd_v0.c
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < board/mmc1-card-detect.patch
	patch -s --fuzz=0 $(@D)/mmcsd_v0.c < board/sd-startup.patch
	cat ../../src/sd_high_speed.inc src/sbl/sd_rom.inc >> $(@D)/mmcsd_v0.c
	sed 's|\.\./example\.syscfg|example.syscfg|g' $(SBL)/ti-arm-clang/makefile > $(@D)/firmware.mk
	# Time the actual DDR and UDMA work inside SysConfig's System_init.
	$(MAKE) -B -C $(@D) -f firmware.mk $(TI_FLAGS) $(CONSOLE_FLAGS) \
		--eval='bootloader_rprc.obj: private DEFINES += -DSW_VERSION=$(SW_VERSION)' \
		--eval='ti_drivers_config.obj: firmware.mk' \
		--eval='ti_drivers_config.obj: private DEFINES += -DDDR_init=Sbl_initDDR -DUdma_init=Sbl_initUdma' \
		FILES_release='ddr.c mmcsd_v0.c uart_v0.c console.c bootloader_rprc.c' OUTNAME=sbl.out BOOTIMAGE_BIN_NAME=$(@F) $(@F)

$(OBJ)/sbl/tiboot3.bin: $(SBL_BIN) $(BOARDCFG)/boardcfg_blob.bin $(BOARDCFG)/boardcfg_sbldata_blob.bin \
		$(FW)/sysfw-hs-fs-enc.bin $(FW)/sysfw-hs-fs-enc-cert.bin $(SIGN)/rom_image_gen.py $(KEY)
	cd $(OBJ)/sbl && python3 $(SIGN)/rom_image_gen.py --swrv 1 --sbl-bin $< --sbl-loadaddr 0x43c40000 \
		--sysfw-bin $(FW)/sysfw-hs-fs-enc.bin --sysfw-inner-cert $(FW)/sysfw-hs-fs-enc-cert.bin --sysfw-loadaddr 0x40000 \
		--boardcfg-blob $(BOARDCFG)/boardcfg_blob.bin --bcfg-loadaddr 0x67000 --enable-sbldata yes \
		--boardcfg-sbldata-blob $(BOARDCFG)/boardcfg_sbldata_blob.bin --bcfg-sbldata-loadaddr 0x43c7c800 \
		--key $(KEY) --rom-image $@
	openssl x509 -inform DER -in $@ -noout

# The SBL rejects any RPRC whose version differs from the SDK's SW_VERSION.
ifneq ($(MAKECMDGOALS),clean)
include $(MCU)/imports.mak
endif

$(OBJ)/%.rprc: $(OBJ)/%.out $(MCU)/imports.mak $(BOOT_TOOLS)/out2rprc/elf2rprc.js Makefile
	$(NODE) $(BOOT_TOOLS)/out2rprc/elf2rprc.js $< "$(SW_VERSION)" $@
	test -s $@

$(OBJ)/app: $(OBJ)/wkup/wkup.rprc $(OBJ)/dsp/dsp.rprc board/check-rprc.py Makefile
	python3 board/check-rprc.py "$(SW_VERSION)" $(filter %.rprc,$^)
	cd $(OBJ) && $(NODE) $(BOOT_TOOLS)/multicoreImageGen/multicoreImageGen.js --devID 55 \
		--out app.multicore wkup/wkup.rprc@1 dsp/dsp.rprc@3
	# TIFS moves the authenticated payload to the certificate start in SRAM or DDR.
	cd $(OBJ) && python3 $(SIGN)/appimage_x509_cert_gen.py --bin app.multicore --authtype 2 \
		--loadaddr C2000000 --key $(KEY) --keyversion 1.5 --output $@
	openssl x509 -inform DER -in $@ -noout

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
