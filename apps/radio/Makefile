# SPDX-License-Identifier: AGPL-3.0-or-later
APP = radio
SRC = radio.c ui.c svc.c net.c ambe.c dmr.c codeplug.c audio.c ipc.c jw.c sha256.c
CFLAGS = -pthread
LDLIBS = -lpthread
# the code plug's schemas go in the app's folder, beside the program (schema/README.md)
EXTRA = schema/codeplug-2.json schema/dmr-1.json
include $(T48_SDK)/share/t48/app.mk

# the tools: a test DMR master and a vocoder check, for the phone and this PC
TOOLS_ARM = $(O)/arm/tools/dmrmaster $(O)/arm/tools/ambetest
TOOLS_HOST = $(O)/host/tools/dmrmaster
tools: $(TOOLS_ARM) $(TOOLS_HOST)
$(O)/arm/tools/dmrmaster: tools/dmrmaster.c dmr.c sha256.c dmr.h homebrew.h sha256.h
	@mkdir -p $(@D)
	$(ARM_CC) -Os $(T48_FLAGS) -static -s -o $@ tools/dmrmaster.c dmr.c sha256.c
$(O)/arm/tools/ambetest: tools/ambetest.c ambe.c ambe.h
	@mkdir -p $(@D)
	$(ARM_CC) -Os $(T48_FLAGS) -static -s -o $@ tools/ambetest.c ambe.c -lm
$(O)/host/tools/dmrmaster: tools/dmrmaster.c dmr.c sha256.c dmr.h homebrew.h sha256.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/dmrmaster.c dmr.c sha256.c

# DMR coding against MMDVMHost's vectors
$(O)/host/tests/test_dmr: tests/test_dmr.c dmr.c dmr.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_dmr.c dmr.c
test-dmr: $(O)/host/tests/test_dmr
	$(O)/host/tests/test_dmr tests/dmr-vectors.txt

# the code plug on its own: version 2 kept whole, version 1 read, the refusals
$(O)/host/tests/test_codeplug: tests/test_codeplug.c codeplug.c codeplug.h jw.c jw.h $(HOST_LIB)
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -I$(T48_SHARE)/libt48/include -o $@ tests/test_codeplug.c codeplug.c jw.c $(HOST_LIB)
test-codeplug: $(O)/host/tests/test_codeplug
	$(O)/host/tests/test_codeplug

# the example code plug against the schemas; skipped without python3's jsonschema
check-schema:
	@python3 tools/check-codeplug.py schema/example.json; r=$$?; if [ $$r = 2 ]; then echo "check-schema: no jsonschema 4.18 or later, skipped"; elif [ $$r != 0 ]; then exit 1; fi

check: test-dmr test-codeplug check-schema check-net
check-net: $(O)/host/$(APP)/$(APP) $(O)/host/tools/dmrmaster
	sh tests/net/net-test.sh $(O) "$(SIM)"
all: tools
.PHONY: tools test-dmr test-codeplug check-schema check-net

# the smoke test looks in an empty sysfs, not this PC's
export T48_SYS = $(abspath $(O))/nosys
