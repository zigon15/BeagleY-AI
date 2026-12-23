include $(PLATFORM)/sample.mk
MCU_CFG += $(PLATFORM)/display.syscfg
MCU_SRC := $(PLATFORM)/sample_worker.c $(MEDIA) $(PLOT) $(RASTER) $(wildcard $(LIB)/display/*.c)
