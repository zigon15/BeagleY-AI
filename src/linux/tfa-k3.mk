# Included by TF-A in place of its platform makefile. Keep the SDK read-only.
include plat/ti/k3/platform.mk

k3_soc := $(PLAT_PATH)/board/$(TARGET_BOARD)/soc.c
BL31_SOURCES := $(filter-out $(k3_soc),$(BL31_SOURCES)) \
	$(BUILD_BASE)/soc.c drivers/delay_timer/delay_timer.c

$(BUILD_BASE)/soc.c: $(k3_soc) $(dir $(PLAT_MAKEFILE_FULL))tfa-dm-delay.patch
	mkdir -p "$(@D)"
	patch -s --batch --fuzz=0 -o "$@" "$<" < "$(word 2,$^)"
