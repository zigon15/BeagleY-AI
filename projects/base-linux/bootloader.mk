# Build all software-controlled console stages for stock HS-FS BeagleY-AI.
BOOT_OBJ := $(OBJ)/boot
BOOT_DEPS := $(abspath ../../sdk/beagley-boot)
UBOOT_ARCHIVE := $(BOOT_DEPS)/u-boot-919ec3c.tar.gz
UBOOT_SRC := $(BOOT_OBJ)/u-boot
R5_PREFIX := $(SDK)/k3r5-devkit/sysroots/x86_64-arago-linux/usr/bin/arm-oe-eabi/arm-oe-eabi-
BL31 := $(BOOT_OBJ)/atf/k3/lite/release/bl31.bin
TEE := $(BOOT_OBJ)/optee/core/tee-pager_v2.bin
TEE_SRC := $(BOOT_OBJ)/optee-src
SPL_R5 := $(BOOT_OBJ)/r5/tiboot3-j722s-hs-fs-evm.bin
SPL_A53 := $(BOOT_OBJ)/a53/tispl.bin
UBOOT := $(BOOT_OBJ)/a53/u-boot.img
FW := $(BOOT_DEPS)/ti-firmware
SYSFW := $(addprefix $(FW)/ti-sysfw/ti-fs-firmware-j722s-,hs-enc.bin hs-cert.bin hs-fs-enc.bin hs-fs-cert.bin)
DM_FW := $(FW)/ti-dm/j722s/ipc_echo_testb_mcu1_0_release_strip.xer5f
BOOT_PATH := $(BOOT_DEPS)/venv/bin:$(PATH)

_image: $(SPL_R5) $(SPL_A53) $(UBOOT)
export SPL_R5 SPL_A53 UBOOT

$(UBOOT_SRC)/.prepared: $(UBOOT_ARCHIVE) ../../src/linux/beagley-boot.patch ../../src/linux/console.dtsi \
		src/boot/dm-handoff.patch bootloader.mk
	mkdir -p "$(UBOOT_SRC)"
	tar -xzmf "$(UBOOT_ARCHIVE)" --strip-components=1 -C "$(UBOOT_SRC)"
	patch -s --fuzz=0 -d "$(UBOOT_SRC)" -p1 < ../../src/linux/beagley-boot.patch
	patch -s --fuzz=0 -d "$(UBOOT_SRC)" -p1 < src/boot/dm-handoff.patch
	cp ../../src/linux/console.dtsi "$(UBOOT_SRC)/arch/arm/dts/"
	touch "$@"

$(BL31): bootloader.mk ../../src/linux/tfa-k3.mk ../../src/linux/tfa-dm-delay.patch
	$(MAKE) -B -C "$(SDK)/board-support/trusted-firmware-a-2.12+git" BUILD_BASE="$(BOOT_OBJ)/atf" \
		PLAT_MAKEFILE_FULL="$(abspath ../../src/linux/tfa-k3.mk)" \
		CROSS_COMPILE="$(CROSS_COMPILE)" PLAT=k3 TARGET_BOARD=lite SPD=opteed K3_USART=0 K3_USART_BAUD=1000000 bl31

$(TEE): bootloader.mk
	# K3 hard-codes the baud rate in a header. Patch a private copy only.
	mkdir -p "$(TEE_SRC)"
	cp -af --reflink=auto "$(SDK)/board-support/optee-os-4.5.0+git/." "$(TEE_SRC)/"
	sed -i 's/^#define CONSOLE_BAUDRATE .*/#define CONSOLE_BAUDRATE 1000000/' "$(TEE_SRC)/core/arch/arm/plat-k3/platform_config.h"
	grep -qx '#define CONSOLE_BAUDRATE 1000000' "$(TEE_SRC)/core/arch/arm/plat-k3/platform_config.h"
	PYTHONDONTWRITEBYTECODE=1 PATH="$(BOOT_PATH)" $(MAKE) -C "$(TEE_SRC)" O="$(BOOT_OBJ)/optee" \
		CROSS_COMPILE="$(R5_PREFIX)" CROSS_COMPILE64="$(CROSS_COMPILE)" PLATFORM=k3-am62x \
		CFLAGS64="--sysroot=$(ROOTS)/aarch64-oe-linux" CFG_ARM64_core=y CFG_WITH_SOFTWARE_PRNG=y CFG_CONSOLE_UART=0 "$@"
	test -s "$@" && touch "$@"

$(SPL_R5): $(UBOOT_SRC)/.prepared $(SYSFW)
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(R5_PREFIX)" am67a_beagley_ai_r5_defconfig
	$(UBOOT_SRC)/scripts/config --file "$(@D)/.config" --set-val BAUDRATE 1000000
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(R5_PREFIX)" olddefconfig
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(R5_PREFIX)" BINMAN_INDIRS="$(FW)"
	test -s "$@"

$(SPL_A53) $(UBOOT) &: $(UBOOT_SRC)/.prepared $(BL31) $(TEE) $(DM_FW)
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(CROSS_COMPILE)" am67a_beagley_ai_a53_defconfig
	# A53 SPL must be able to report the R5 trace before probing any TI-SCI devices.
	$(UBOOT_SRC)/scripts/config --file "$(@D)/.config" --set-val BAUDRATE 1000000 --disable CMD_NET --disable BOOTDEV_ETH \
		--enable DEBUG_UART --enable DEBUG_UART_OMAP --set-val DEBUG_UART_BASE 0x02800000 \
		--set-val DEBUG_UART_CLOCK 48000000 --set-val DEBUG_UART_SHIFT 2
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(CROSS_COMPILE)" olddefconfig
	grep -qx 'CONFIG_DEBUG_UART_OMAP=y' "$(@D)/.config"
	PATH="$(BOOT_PATH)" $(MAKE) -C "$(UBOOT_SRC)" O="$(@D)" CROSS_COMPILE="$(CROSS_COMPILE)" BINMAN_INDIRS="$(FW)" \
		CC="$(CROSS_COMPILE)gcc --sysroot=$(ROOTS)/aarch64-oe-linux" BL31="$(BL31)" TEE="$(TEE)"
	test -s "$(SPL_A53)" && test -s "$(UBOOT)"
