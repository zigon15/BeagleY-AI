include $(PLATFORM)/sample.mk
DSP_SRC := $(PLATFORM)/sample_worker.c $(LIB)/inference/network.c $(MEDIA)
MODEL_DEPS := $(OBJ)/dsp/net.bin $(OBJ)/dsp/io.bin
$(OBJ)/wkup/wkup.out: $(MODEL_DEPS)
$(MODEL_DEPS) &: $(SDK)/tisdk-adas-image-j722s-evm.tar.xz board/model.py
	mkdir -p $(@D)
	python3 -B board/model.py "$<" "$(@D)"
