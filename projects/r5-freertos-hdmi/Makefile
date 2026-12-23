.DELETE_ON_ERROR:
.DEFAULT_GOAL := sd
include ../../src/platform/j722s.mk

_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app pack-sd.sh
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(TOOLS)"

test: private CC := $(CC) $(LIBINC) $(PROJECT_FLAGS)
test: $(OBJ)/mcu/font.h $(OBJ)/wkup/metrics.h $(OBJ)/mcu/coverage.h $(OBJ)/mcu/filters.h $(OBJ)/mcu/noise_profile.h $(OBJ)/mcu/tuning.h
	mkdir -p $(OBJ)/host
	$(foreach size,640:480 1280:720 1920:1080,$(CC) -std=c11 -O2 -Wall -Wextra -Werror \
		-DMEDIA_WIDTH=$(firstword $(subst :, ,$(size))) -DMEDIA_HEIGHT=$(lastword $(subst :, ,$(size))) \
		-I$(OBJ)/mcu -I$(OBJ)/wkup tests/canvas.c $(RASTER) $(PLOT) $(MEDIA) -lm \
		-o $(OBJ)/host/canvas && $(OBJ)/host/canvas || exit 1;)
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
		-I$(OBJ)/wkup tests/frames.c $(DASHBOARD) -lm -o $(OBJ)/host/frames
	$(OBJ)/host/frames
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/dashboard.c $(DASHBOARD) -lm -o $(OBJ)/host/dashboard
	$(OBJ)/host/dashboard $(OUT)/work/camera.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/plot.c $(RASTER) src/app/demo.c $(PLOT) $(MEDIA) -lm -o $(OBJ)/host/plot
	$(OBJ)/host/plot $(OUT)/work/plot.ppm
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/shared -Isrc/mcu -Isrc/app -I$(OBJ)/mcu \
		-I$(OBJ)/wkup tests/raster.c tests/reference.c $(RASTER) src/app/demo.c \
		$(PLOT) $(MEDIA) -lm -o $(OBJ)/host/raster
	$(OBJ)/host/raster $(OUT)/work/difference.pgm
