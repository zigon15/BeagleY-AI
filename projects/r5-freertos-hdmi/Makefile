.DELETE_ON_ERROR:
.DEFAULT_GOAL := sd
include ../../src/platform/j722s.mk

_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app $(OBJ)/dsp/data.img $(VISION) pack-sd.sh layout.json
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(TOOLS)"

test: private CC := $(CC) $(LIBINC) $(PROJECT_FLAGS)
test: $(OBJ)/mcu/font.h $(OBJ)/wkup/metrics.h $(OBJ)/mcu/coverage.h $(OBJ)/mcu/filters.h $(OBJ)/mcu/noise_profile.h $(OBJ)/mcu/tuning.h $(OBJ)/dsp/model_layout.h $(OBJ)/dsp/data.img $(VISION)
	mkdir -p $(OBJ)/host
	python3 -B tests/components.py --headers-only
	$(foreach size,640:480 1280:720 1920:1080,$(CC) -std=c11 -O2 -Wall -Wextra -Werror \
		-DMEDIA_WIDTH=$(firstword $(subst :, ,$(size))) -DMEDIA_HEIGHT=$(lastword $(subst :, ,$(size))) \
		-I$(OBJ)/mcu -I$(OBJ)/wkup tests/canvas.c $(RASTER) $(PLOT) $(MEDIA) -lm \
		-o $(OBJ)/host/canvas && $(OBJ)/host/canvas || exit 1;)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/app -Isrc/shared $(MODEL_INC) '-DMBEDTLS_CONFIG_FILE="sha_config.h"' \
		tests/model_store.c src/app/model_store.c $(LIB)/storage/asset.c $(SHA) -o $(OBJ)/host/model_store
	$(OBJ)/host/model_store $(OBJ)/dsp/data.img $(OBJ)/dsp/models
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DSOC_J722S -DBUILD_MCU_R5 -isystem $(MCU)/source \
		-Isrc/shared -Isrc/app -Isrc/mcu tests/control.c src/app/command.c $(LIB)/display/clocks.c -o $(OBJ)/host/control
	$(OBJ)/host/control
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -I$(OBJ)/mcu \
		tests/transfers.c $(MEDIA) $(RASTER) -o $(OBJ)/host/transfers
	$(OBJ)/host/transfers
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu tests/present.c -o $(OBJ)/host/present
	$(OBJ)/host/present
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -isystem $(MCU)/source \
		-Isrc/shared -Isrc/mcu -I$(OBJ)/mcu tests/scaler.c -o $(OBJ)/host/scaler
	$(OBJ)/host/scaler
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -I$(OBJ)/mcu \
		tests/meter.c $(MEDIA) -lm -o $(OBJ)/host/meter
	$(OBJ)/host/meter
	$(CC) -std=c11 -fgnu89-inline -O2 -Wall -Wextra -Werror -DSOC_J722S -DBUILD_MCU_R5 \
		-DMCU_PLUS_SDK -DVPAC3L -DVHWA_M2M_VPAC_INSTANCE=0 -isystem $(MCU)/source -isystem $(VHWA) \
		-Isrc/shared -Isrc/mcu -I$(OBJ)/mcu -ffunction-sections -Wl,--gc-sections tests/viss.c -lm -o $(OBJ)/host/viss
	$(OBJ)/host/viss
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup -I$(OBJ)/dsp tests/frames.c $(DASHBOARD) -lm -o $(OBJ)/host/frames
	$(OBJ)/host/frames
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup -I$(OBJ)/dsp tests/alignment.c $(DASHBOARD) -lm -o $(OBJ)/host/alignment
	$(OBJ)/host/alignment
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/dsp tests/segment.c $(MEDIA) -o $(OBJ)/host/segment
	$(OBJ)/host/segment $(OBJ)/host/input.bin
	$(CC) -std=c11 -O2 -Wall -Werror -DSOC_J722S -Isrc/shared -Isrc/dsp \
		-isystem $(SDK)/ivision -isystem $(TIDL)/arm-tidl/rt/inc tests/detection_layer.c -o $(OBJ)/host/detection_layer
	python3 tests/infer.py $(TIDL)/ti_dl/test/PC_dsp_test_dl_algo.out $(OBJ)/host
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -Isrc/dsp -I$(OBJ)/mcu \
		-I$(OBJ)/wkup -I$(OBJ)/dsp tests/vision.c $(DASHBOARD) -lm -o $(OBJ)/host/vision
	$(OBJ)/host/vision $(OBJ)/host
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -Isrc/dsp -I$(OBJ)/mcu \
		-I$(OBJ)/wkup -I$(OBJ)/dsp tests/dashboard.c $(DASHBOARD) -lm -o $(OBJ)/host/dashboard
	$(OBJ)/host/dashboard $(OUT)/work/camera.ppm $(OBJ)/host/mask.bin $(OBJ)/host/detections.bin \
		$(OBJ)/dsp/elephant.bin $(OUT)/work/yolo.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/plot.c $(RASTER) src/app/demo.c $(PLOT) $(MEDIA) -lm -o $(OBJ)/host/plot
	$(OBJ)/host/plot $(OUT)/work/plot.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/raster.c tests/reference.c $(RASTER) src/app/demo.c \
		$(PLOT) $(MEDIA) -lm -o $(OBJ)/host/raster
	$(OBJ)/host/raster $(OUT)/work/difference.pgm

$(ASSETS) &: $(SDK)/tisdk-adas-image-j722s-evm.tar.xz board/model.py
	mkdir -p $(@D)
	python3 board/model.py extract $< $(@D)

$(OBJ)/dsp/elephant.bin: $(OBJ)/dsp/elephant.jpg board/elephant.c $(STB)/stb_image.h Makefile
	$(CC) -O2 -I$(STB) board/elephant.c -o $(@D)/elephant
	$(@D)/elephant $< $@

$(OBJ)/dsp/model_layout.h $(OBJ)/dsp/data.img &: $(MODEL) board/model.py
	python3 board/model.py pack $(@D)

$(VISION) &: board/vision.py board/assets.json board/samples.c $(STB)/stb_image.h $(OBJ)/dsp/data.img \
		$(wildcard $(ZOO)/*) $(TIDL)/ti_dl/utils/tidlModelImport/out/tidl_model_import.out
	$(CC) -O2 -I$(STB) board/samples.c -o $(OBJ)/dsp/samples
	python3 -B board/vision.py $(ZOO) $(TIDL)/ti_dl $(OBJ)/dsp
