PROJECT_FLAGS := -DVIDEO_SLOTS=8
DASHBOARD := $(MEDIA) $(PLOT) $(RASTER) src/app/scenes.c src/app/rgb.c $(LIB)/core/cpu.c
WKUP_SRC := $(MEDIA) $(PLOT) $(LIB)/core/cpu.c
MCU_SRC := $(MEDIA) $(RASTER) $(LIB)/core/dma/bcdma.c $(wildcard $(LIB)/camera/*.c $(LIB)/display/*.c)
MCU_CFG := src/mcu/mcu.syscfg $(PLATFORM)/display.syscfg $(PLATFORM)/camera.syscfg
