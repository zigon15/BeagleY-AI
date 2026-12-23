PROJECT_FLAGS := -DPLATFORM_SAMPLE
WKUP_CFG := $(PLATFORM)/console.syscfg
IPC_CFG := $(PLATFORM)/shared.syscfg
WKUP_SRC := $(PLATFORM)/sample_console.c
MCU_CFG := $(PLATFORM)/mcu.syscfg
SHARED += $(LIB)/r5-line.inc
_image: $(OBJ)/sbl/tiboot3.bin $(OBJ)/app pack-sd.sh layout.json
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(TOOLS)"
test:
	mkdir -p $(OBJ)/host
	$(CC) -std=c11 -Wall -Wextra -Werror $(INCS) tests/console.c -o $(OBJ)/host/console
	$(OBJ)/host/console
