PROJECT_FLAGS := -DVIDEO_SLOTS=8
ASSETS := $(addprefix $(OBJ)/dsp/,net.bin io_1.bin yolo.bin yolo_io.bin elephant.jpg)
MODEL := $(ASSETS) $(OBJ)/dsp/elephant.bin
ZOO := $(TOOLS)/hdmi-models
PACKS := $(foreach model,faces classify pose depth pose6d,$(addprefix $(OBJ)/dsp/models/$(model).,bin io ref))
VISION := $(OBJ)/dsp/model_files.h $(OBJ)/dsp/imagenet.h $(PACKS)
DASHBOARD := $(MEDIA) $(PLOT) $(RASTER) src/app/scenes.c src/app/rgb.c $(LIB)/core/cpu.c
WKUP_SRC := $(MEDIA) $(PLOT) $(LIB)/core/cpu.c $(LIB)/storage/asset.c
MCU_SRC := $(MEDIA) $(RASTER) $(LIB)/core/dma/bcdma.c $(wildcard $(LIB)/camera/*.c $(LIB)/display/*.c)
DSP_SRC := $(MEDIA) $(LIB)/inference/network.c
DSP_FAULT_HOOK := recordDspFault
DSP_DMA := $(OBJ)/dsp/dmautils_autoincrement_3d.c
DSP_SRC += $(DSP_DMA)
$(DSP_DMA): $(DRIVERS)/dmautils/src/dmautils_autoincrement_3d.c board/dru.patch
	mkdir -p $(@D)
	tr -d '\r' < $< > $@
	patch -s --fuzz=0 $@ < board/dru.patch
MODEL_DEPS := $(OBJ)/dsp/model_layout.h $(VISION)
WKUP_FAT := 1
MCU_CFG := src/mcu/mcu.syscfg $(PLATFORM)/display.syscfg $(PLATFORM)/camera.syscfg
