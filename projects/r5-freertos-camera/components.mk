include $(PLATFORM)/sample.mk
MCU_CFG += $(PLATFORM)/camera.syscfg
MCU_SRC := $(PLATFORM)/sample_worker.c $(MEDIA) $(wildcard $(LIB)/camera/*.c)
