# SPDX-License-Identifier: AGPL-3.0-or-later
APP = radiohead
SRC = radiohead.c ui.c svc.c net.c m17.c ysf.c dstar.c echolink.c allstar.c md5.c ambe.c vmod.c rfoundry.c rfppp.c dmr.c dmrid.c codeplug.c audio.c ipc.c jw.c sha256.c
CFLAGS = -pthread
LDLIBS = -lpthread
# the code plug's schemas go in the app's folder, beside the program (schema/README.md)
# and libgsm's licence, from its release (below). Codec2 is in its module (../radiohead.codec2).
EXTRA = schema/codeplug-2.json schema/dmr-1.json schema/ysf-1.json schema/dstar-1.json schema/sdr-1.json schema/m17-1.json schema/echolink-1.json schema/allstar-1.json $(O)/LICENSE.gsm
# the code plug editor, the phone's web setup page's page for RadioHead (firmware API level 14):
# copied from radio-codeplug-editor by its tools/to-radio.sh, not edited here
WEB = web
# an SDR receiver: the session, the spectrum store, the waterfall and the
# tuner, shared with the UberSDR app (lib/sdr)
include ../../lib/sdr/sdr.mk
include $(T48_SDK)/share/t48/app.mk

# Codec2: M17 voice is the Codec2 module's now (../radiohead.codec2); the test
# reflector and c2bench still build it here
include codec2.mk

# GSM 06.10 full rate for EchoLink, from libgsm's release (Jutta Degener and
# Carsten Bormann, TU Berlin), built here as a static library for the phone and
# for this PC. Integer only, so the phone's lack of an FPU costs nothing. Its
# COPYRIGHT goes in the app folder as LICENSE.gsm. Only the codec's files are
# built, not toast. SASR: >> on a negative number is arithmetic, as on ARM and x86.
GSM_VERSION = 1.0.22
GSM_SHA256 = f0072e91f6bb85a878b2f6dbf4a0b7c850c4deb8049d554c65340b3bf69df0ac
GSM = $(O)/gsm-1.0-pl22
GSM_FILES = add.c code.c decode.c gsm_create.c gsm_decode.c gsm_destroy.c gsm_encode.c gsm_option.c long_term.c lpc.c \
	preprocess.c rpe.c short_term.c table.c
GSM_CFLAGS = -O2 -DSASR -DNeedFunctionPrototypes=1 -w -ffunction-sections -fdata-sections -I$(GSM)/inc

$(O)/gsm-$(GSM_VERSION).tar.gz:
	@mkdir -p $(@D)
	curl -fsSL -o $@.part https://www.quut.com/gsm/gsm-$(GSM_VERSION).tar.gz
	echo "$(GSM_SHA256)  $@.part" | sha256sum -c -
	mv $@.part $@
$(GSM)/inc/gsm.h: $(O)/gsm-$(GSM_VERSION).tar.gz
	tar -C $(O) -xzf $<
	touch $@
$(GSM)/src/%.c: $(GSM)/inc/gsm.h ;
GSM_ARM_OBJ = $(addprefix $(O)/gsm-arm/,$(GSM_FILES:.c=.o))
GSM_HOST_OBJ = $(addprefix $(O)/gsm-host/,$(GSM_FILES:.c=.o))
$(GSM_ARM_OBJ): $(O)/gsm-arm/%.o: $(GSM)/src/%.c
	@mkdir -p $(@D)
	$(ARM_CC) $(GSM_CFLAGS) -c -o $@ $<
$(GSM_HOST_OBJ): $(O)/gsm-host/%.o: $(GSM)/src/%.c
	@mkdir -p $(@D)
	$(HOST_CC) $(GSM_CFLAGS) -g -c -o $@ $<
$(O)/gsm-arm/libgsm.a: $(GSM_ARM_OBJ)
	rm -f $@ && $(ARM_AR) rcs $@ $^
$(O)/gsm-host/libgsm.a: $(GSM_HOST_OBJ)
	rm -f $@ && $(HOST_AR) rcs $@ $^
$(O)/LICENSE.gsm: $(GSM)/inc/gsm.h
	cp $(GSM)/COPYRIGHT $@
GSM_INC = -I$(GSM)/inc

$(O)/arm/$(APP)/$(APP): $(O)/gsm-arm/libgsm.a $(O)/LICENSE.gsm
$(O)/arm/$(APP)/$(APP): CFLAGS += $(GSM_INC)
$(O)/arm/$(APP)/$(APP): LDLIBS += $(O)/gsm-arm/libgsm.a
# AllStarLink's token over https://, and the SDR's https:// and wss://, through
# the firmware's TLS helper (app API 12): the app carries no TLS of its own.
# The unit tests build allstar.c without AS_TLS, and without libt48.
$(O)/arm/$(APP)/$(APP): CFLAGS += -DAS_TLS
$(O)/arm/$(APP)/$(APP): LDLIBS += -lopus -lz
$(O)/host/$(APP)/$(APP): CFLAGS += -DAS_TLS
$(O)/host/$(APP)/$(APP): LDLIBS += -lopus -lz
$(O)/host/$(APP)/$(APP): $(O)/gsm-host/libgsm.a $(O)/LICENSE.gsm
$(O)/host/$(APP)/$(APP): CFLAGS += $(GSM_INC)
$(O)/host/$(APP)/$(APP): LDLIBS += $(O)/gsm-host/libgsm.a

# the tools: a test DMR master, a test YSF reflector, a test D-STAR reflector, a test M17 reflector, a test EchoLink node and vocoder checks, for the phone and this PC
TOOLS_ARM = $(O)/arm/tools/dmrmaster $(O)/arm/tools/ysfrefl $(O)/arm/tools/dsrefl $(O)/arm/tools/m17refl $(O)/arm/tools/elnode $(O)/arm/tools/asnode $(O)/arm/tools/ambetest $(O)/arm/tools/c2bench
TOOLS_HOST = $(O)/host/tools/dmrmaster $(O)/host/tools/ysfrefl $(O)/host/tools/dsrefl $(O)/host/tools/m17refl $(O)/host/tools/elnode $(O)/host/tools/asnode $(O)/host/tools/c2bench
tools: $(TOOLS_ARM) $(TOOLS_HOST)
$(O)/arm/tools/dmrmaster: tools/dmrmaster.c dmr.c sha256.c dmr.h homebrew.h sha256.h
	@mkdir -p $(@D)
	$(ARM_CC) -Os $(T48_FLAGS) -static -s -o $@ tools/dmrmaster.c dmr.c sha256.c
$(O)/arm/tools/ambetest: tools/ambetest.c ambe.c ambe.h
	@mkdir -p $(@D)
	$(ARM_CC) -Os $(T48_FLAGS) -static -s -o $@ tools/ambetest.c ambe.c -lm
# how long Codec2 3200 takes, on the phone (or under qemu-arm)
$(O)/arm/tools/c2bench: tools/c2bench.c $(O)/c2-arm/libcodec2.a
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) $(C2_INC) -static -s -o $@ tools/c2bench.c $(O)/c2-arm/libcodec2.a -lm
$(O)/host/tools/c2bench: tools/c2bench.c $(O)/c2-host/libcodec2.a
	@mkdir -p $(@D)
	$(HOST_CC) -O2 $(T48_FLAGS) $(C2_INC) -o $@ tools/c2bench.c $(O)/c2-host/libcodec2.a -lm
$(O)/host/tools/dmrmaster: tools/dmrmaster.c dmr.c sha256.c dmr.h homebrew.h sha256.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/dmrmaster.c dmr.c sha256.c
$(O)/arm/tools/ysfrefl: tools/ysfrefl.c ysf.c ysf.h net.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -static -s -o $@ tools/ysfrefl.c ysf.c
$(O)/host/tools/ysfrefl: tools/ysfrefl.c ysf.c ysf.h net.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/ysfrefl.c ysf.c
$(O)/arm/tools/dsrefl: tools/dsrefl.c dstar.c dstar.h net.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -static -s -o $@ tools/dsrefl.c dstar.c
$(O)/host/tools/dsrefl: tools/dsrefl.c dstar.c dstar.h net.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/dsrefl.c dstar.c
$(O)/arm/tools/m17refl: tools/m17refl.c m17.c m17.h net.h $(O)/c2-arm/libcodec2.a
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) $(C2_INC) -static -s -o $@ tools/m17refl.c m17.c $(O)/c2-arm/libcodec2.a -lm
$(O)/host/tools/m17refl: tools/m17refl.c m17.c m17.h net.h $(O)/c2-host/libcodec2.a
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) $(C2_INC) -o $@ tools/m17refl.c m17.c $(O)/c2-host/libcodec2.a -lm

$(O)/arm/tools/elnode: tools/elnode.c echolink.c echolink.h md5.c md5.h net.h $(O)/gsm-arm/libgsm.a
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) $(GSM_INC) -static -s -o $@ tools/elnode.c echolink.c md5.c $(O)/gsm-arm/libgsm.a
$(O)/host/tools/elnode: tools/elnode.c echolink.c echolink.h md5.c md5.h net.h $(O)/gsm-host/libgsm.a
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) $(GSM_INC) -o $@ tools/elnode.c echolink.c md5.c $(O)/gsm-host/libgsm.a

$(O)/arm/tools/asnode: tools/asnode.c md5.c md5.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -static -s -o $@ tools/asnode.c md5.c
$(O)/host/tools/asnode: tools/asnode.c md5.c md5.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/asnode.c md5.c

# AllStarLink as an app: G.711, App Authentication, DNS, and the IAX2 client frame by frame
$(O)/host/tests/test_allstar: tests/test_allstar.c allstar.c allstar.h md5.c md5.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_allstar.c allstar.c md5.c -lpthread
test-allstar: $(O)/host/tests/test_allstar
	$(O)/host/tests/test_allstar

# EchoLink's packets, the addressing server's messages and GSM, against MicroLink's notes and svxlink
$(O)/host/tests/test_echolink: tests/test_echolink.c echolink.c echolink.h md5.c md5.h $(O)/gsm-host/libgsm.a
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) $(GSM_INC) -fsanitize=address,undefined -o $@ tests/test_echolink.c echolink.c md5.c $(O)/gsm-host/libgsm.a -lm
test-echolink: $(O)/host/tests/test_echolink
	$(O)/host/tests/test_echolink

# System Fusion's coding against MMDVM_CM's vectors
$(O)/host/tests/test_ysf: tests/test_ysf.c ysf.c ysf.h net.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_ysf.c ysf.c
test-ysf: $(O)/host/tests/test_ysf
	$(O)/host/tests/test_ysf tests/ysf-vectors.txt

# D-STAR's header CRC against MMDVMHost's, its slow data and DExtra and DCS
$(O)/host/tests/test_dstar: tests/test_dstar.c dstar.c dstar.h net.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_dstar.c dstar.c
test-dstar: $(O)/host/tests/test_dstar
	$(O)/host/tests/test_dstar tests/dstar-vectors.txt

# M17 addresses and packets against the specification's examples
$(O)/host/tests/test_m17: tests/test_m17.c m17.c m17.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_m17.c m17.c
test-m17: $(O)/host/tests/test_m17
	$(O)/host/tests/test_m17

# DMR coding against MMDVMHost's vectors
$(O)/host/tests/test_dmr: tests/test_dmr.c dmr.c dmr.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_dmr.c dmr.c
test-dmr: $(O)/host/tests/test_dmr
	$(O)/host/tests/test_dmr tests/dmr-vectors.txt

# DMR callers' names: the cache, its rests and its thread, against a stand-in service
$(O)/host/tests/test_dmrid: tests/test_dmrid.c dmrid.c dmrid.h jw.c jw.h $(HOST_LIB)
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -I$(T48_SHARE)/libt48/include -o $@ tests/test_dmrid.c dmrid.c jw.c $(HOST_LIB) -lpthread
test-dmrid: $(O)/host/tests/test_dmrid
	$(O)/host/tests/test_dmrid

# the code plug on its own: version 2 kept whole, version 1 read, the refusals
$(O)/host/tests/test_codeplug: tests/test_codeplug.c codeplug.c codeplug.h jw.c jw.h m17.c m17.h echolink.c echolink.h allstar.c allstar.h md5.c md5.h $(HOST_LIB)
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -I$(T48_SHARE)/libt48/include -o $@ tests/test_codeplug.c codeplug.c jw.c m17.c echolink.c allstar.c md5.c $(HOST_LIB) -lpthread
test-codeplug: $(O)/host/tests/test_codeplug
	$(O)/host/tests/test_codeplug

# the example code plug, and the M17 and EchoLink tests' ones, against the schemas; skipped without python3's jsonschema
check-schema:
	@mkdir -p $(O) && sed 's/@PORT@/62031/; s/@M17PORT@/17000/' tests/net/codeplug-m17.json > $(O)/codeplug-m17.json
	@sed 's/@ELDIR@/5200/; s/@ELPORT@/5198/; s/@ELRTP@/45198/' tests/net/codeplug-el.json > $(O)/codeplug-el.json
	@sed 's/@ELDIR@/5200/; s/@ELPX@/8100/' tests/net/codeplug-el-proxy.json > $(O)/codeplug-el-proxy.json
	@sed 's/@ELDIR@/5200/' tests/net/codeplug-el-auto.json > $(O)/codeplug-el-auto.json
	@sed 's/@ASPORT@/4569/g; s/@ASAPI@/4580/g' tests/net/codeplug-as.json > $(O)/codeplug-as.json
	@sed 's/@PORT@/62031/; s/@YSFPORT@/42000/' tests/net/codeplug-ysf.json > $(O)/codeplug-ysf.json
	@sed 's/@PORT@/62031/; s/@YSFPORT@/42000/; s/@AMBEPORT@/2460/' tests/net/codeplug-amb.json > $(O)/codeplug-amb.json
	@sed 's/@PORT@/62031/; s/@YSFPORT@/42000/; s/@AMBEPORT@/2460/' tests/net/codeplug-codecs.json > $(O)/codeplug-codecs.json
	@sed 's/@PORT@/62031/' tests/net/codeplug-zones.json > $(O)/codeplug-zones.json
	@sed 's/@PORT@/62031/; s/@DSXPORT@/30001/; s/@DSDPORT@/30051/' tests/net/codeplug-ds.json > $(O)/codeplug-ds.json
	@sed 's/@PORT@/62031/; s/@SDRPORT@/8073/' tests/net/codeplug-sdr.json > $(O)/codeplug-sdr.json
	@python3 tools/check-codeplug.py schema/example.json $(O)/codeplug-m17.json $(O)/codeplug-el.json $(O)/codeplug-el-proxy.json $(O)/codeplug-el-auto.json $(O)/codeplug-as.json $(O)/codeplug-ysf.json $(O)/codeplug-amb.json $(O)/codeplug-codecs.json $(O)/codeplug-zones.json $(O)/codeplug-ds.json $(O)/codeplug-sdr.json tests/net/codeplug-rf.json; r=$$?; if [ $$r = 2 ]; then echo "check-schema: no jsonschema 4.18 or later, skipped"; elif [ $$r != 0 ]; then exit 1; fi

# codec modules: finding them, the Codec2 module against Codec2 here, and modules that go wrong
$(O)/host/tests/test_vmod: tests/test_vmod.c vmod.c vmod.h jw.c jw.h $(O)/c2-host/libcodec2.a $(HOST_LIB)
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) $(C2_INC) -I$(T48_SHARE)/libt48/include -fsanitize=address,undefined -o $@ tests/test_vmod.c vmod.c jw.c $(O)/c2-host/libcodec2.a $(HOST_LIB) -lm
test-vmod: $(O)/host/tests/test_vmod $(O)/codec2mod/host/radiohead.codec2/radiohead.codec2
	$(O)/host/tests/test_vmod $(abspath $(O))/codec2mod/host/radiohead.codec2 $(C2)/raw/hts1a.raw

# a RadioFoundry radio on its cable: ADPCM and checksums against their vectors, PPP end to end, and the link against the stand-in radio
$(O)/host/tools/rfradio: tools/rfradio.c rfoundry.c rfoundry.h rfppp.c rfppp.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/rfradio.c rfoundry.c rfppp.c -lm -lutil
# rfcheck: a RadioFoundry radio through the app's link alone, for a real radio (on the phone) or DM32EMU
$(O)/host/tools/rfcheck: tools/rfcheck.c rfoundry.c rfoundry.h rfppp.c rfppp.h
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -o $@ tools/rfcheck.c rfoundry.c rfppp.c -lm
$(O)/arm/tools/rfcheck: tools/rfcheck.c rfoundry.c rfoundry.h rfppp.c rfppp.h
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -static -s -o $@ tools/rfcheck.c rfoundry.c rfppp.c -lm
$(O)/host/tests/test_rfoundry: tests/test_rfoundry.c rfoundry.c rfoundry.h rfppp.c rfppp.h
	@mkdir -p $(@D)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -fsanitize=address,undefined -o $@ tests/test_rfoundry.c rfoundry.c rfppp.c -lm
test-rfoundry: $(O)/host/tests/test_rfoundry $(O)/host/tools/rfradio
	$(O)/host/tests/test_rfoundry $(O)/host/tools/rfradio

check: test-dmr test-dmrid test-ysf test-dstar test-m17 test-echolink test-allstar test-codeplug test-vmod test-rfoundry check-schema check-net
check-net: $(O)/host/$(APP)/$(APP) $(O)/codec2mod/host/radiohead.codec2/radiohead.codec2 $(O)/host/tools/rfradio $(O)/host/tools/dmrmaster $(O)/host/tools/ysfrefl $(O)/host/tools/dsrefl $(O)/host/tools/m17refl $(O)/host/tools/elnode $(O)/host/tools/asnode
	sh tests/net/net-test.sh $(O) "$(SIM)" $(abspath $(O))/codec2mod/host/radiohead.codec2
all: tools
# the Codec2 module, for this PC, for the tests: M17 needs it
$(O)/codec2mod/host/radiohead.codec2/radiohead.codec2: FORCE
	$(MAKE) -C ../radiohead.codec2 O=$(abspath $(O))/codec2mod $(abspath $(O))/codec2mod/host/radiohead.codec2/radiohead.codec2
FORCE:

.PHONY: test-dmrid test-vmod test-rfoundry tools test-dmr test-ysf test-dstar test-m17 test-echolink test-allstar test-codeplug check-schema check-net

# the smoke test looks in an empty sysfs, not this PC's
export T48_SYS = $(abspath $(O))/nosys
