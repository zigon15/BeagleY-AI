.DEFAULT_GOAL := sd
.DELETE_ON_ERROR:
ROOT := $(abspath ../..)
OUT := $(ROOT)/build/netboot-optimisation
OBJ := $(OUT)/work/obj/wkup
HOST := $(OUT)/work/obj/host
SRC := $(CURDIR)/src
KEY := $(OUT)/work/benchmark.key
export PATH := $(PATH):$(ROOT)/sdk/mtools/usr/bin

.PHONY: sd _image test clean
sd:
	+flock "$(CURDIR)" $(MAKE) --no-print-directory _image

# Use netboot's board setup and real workers. Build a private kernel with
# scheduler hooks and never put the Boot Manager's pairing key in this image.
_image:
	+$(MAKE) -C ../netboot OUT=$(OUT) P3=$(OBJ) KEY=$(KEY) \
		APP_SRC='$(wildcard $(SRC)/*.[ch])' APP_CONFIG='$(SRC)/trace-hooks.h $(CURDIR)/Makefile' \
		APP_FLAGS='-DNETBOOT_RX_LAB -I$(SRC)' APP_EXCLUDE='sd.c menu.c mmcsd_v0.c' \
		$(OBJ)/tiboot3.bin
	bash pack-sd.sh "$(OUT)" "$(OBJ)" "$(ROOT)/sdk/ti-cgt-armllvm_4.0.4.LTS"
	cd $(ROOT) && python3 -B -c 'from projects.netboot import deploy; from pathlib import Path; deploy.snapshot("netboot-optimisation", Path("$(OUT)/sd/sd.img"))'

test: sd
	mkdir -p $(HOST)
	$(CC) -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -O2 -DNETBOOT_RX_LAB -DHOST_UART \
		-Isrc -I../netboot/src/rtos -I../netboot/src/bootstrap -I../../src -I../../src/sa3ul -I$(OBJ) \
		tests/profile.c src/rx-profile.c src/lab.c ../netboot/src/rtos/line.c -o $(HOST)/profile
	$(HOST)/profile
	python3 -B -m unittest discover -s tests

clean:
	flock "$(CURDIR)" rm -rf -- "$(OUT)"
