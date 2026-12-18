# SPDX-License-Identifier: AGPL-3.0-or-later
APP = radio
SRC = radio.c ui.c svc.c net.c m17.c ysf.c dstar.c echolink.c allstar.c md5.c ambe.c dmr.c codeplug.c audio.c ipc.c jw.c sha256.c
CFLAGS = -pthread
LDLIBS = -lpthread
# the code plug's schemas go in the app's folder, beside the program (schema/README.md)
# and Codec2's licence (LGPL-2.1) and libgsm's, from their releases (below)
EXTRA = schema/codeplug-2.json schema/dmr-1.json schema/ysf-1.json schema/dstar-1.json schema/sdr-1.json schema/m17-1.json schema/echolink-1.json schema/allstar-1.json $(O)/LICENSE.codec2 $(O)/LICENSE.gsm
# an SDR receiver: the session, the spectrum store, the waterfall and the
# tuner, shared with the UberSDR app (lib/sdr)
include ../../lib/sdr/sdr.mk
include $(T48_SDK)/share/t48/app.mk

# Codec2 3200 for M17 voice, from its release, built here as a static library
# once for the phone and once for this PC. The phone has no other vocoder for
# it, and no FPU: Codec2 is floating point, so it runs soft-float. Counted
# under qemu-arm against the phone's measured speed (docs/aec.md's bench), a
# 20 ms frame is about 5.1 million instructions to encode, some 14 ms on the
# phone, and 4 million to decode: tight, so check it there with
# tools/c2bench.c. Single-precision constants save 2 to 9% of that.
# LGPL-2.1: its COPYING goes in the app folder as LICENSE.codec2. Needs curl. Only the speech codec's files are built, not the
# modems; codebooks are made from their text files by its generate_codebook,
# as its CMake build does.
CODEC2_VERSION = 1.2.0
CODEC2_SHA256 = cbccae52b2c2ecc5d2757e407da567eb681241ff8dadce39d779a7219dbcf449
C2 = $(O)/codec2-$(CODEC2_VERSION)
C2_FILES = codec2.c codec2_fft.c kiss_fft.c kiss_fftr.c lpc.c nlp.c postfilter.c sine.c interp.c lsp.c mbest.c phase.c \
	quantise.c pack.c newamp1.c
C2_BOOKS = codebook codebookd codebookjmv codebookge codebooknewamp1 codebooknewamp1_energy codebooknewamp2 codebooknewamp2_energy
C2_CFLAGS = -O2 -fsingle-precision-constant -std=gnu99 -w -ffunction-sections -fdata-sections -I$(C2)/src -I$(O)/c2-gen
ARM_AR ?= $(patsubst %gcc,%ar,$(ARM_CC))
HOST_AR ?= ar

$(O)/codec2-$(CODEC2_VERSION).tar.gz:
	@mkdir -p $(@D)
	curl -fsSL -o $@.part https://github.com/drowe67/codec2/archive/refs/tags/$(CODEC2_VERSION).tar.gz
	echo "$(CODEC2_SHA256)  $@.part" | sha256sum -c -
	mv $@.part $@

$(C2)/src/codec2.h: $(O)/codec2-$(CODEC2_VERSION).tar.gz
	tar -C $(O) -xzf $<
	touch $@

# what its CMake build would make: version.h, and the codebooks
$(O)/c2-gen/codebook.c: $(C2)/src/codec2.h
	@mkdir -p $(O)/c2-gen/codec2
	sed -e 's/@CODEC2_VERSION_MAJOR@/1/; s/@CODEC2_VERSION_MINOR@/2/; s/#cmakedefine CODEC2_VERSION_PATCH .*/#define CODEC2_VERSION_PATCH 0/' \
		-e 's/@CODEC2_VERSION@/$(CODEC2_VERSION)/' $(C2)/cmake/version.h.in > $(O)/c2-gen/codec2/version.h
	$(HOST_CC) -O1 -o $(O)/c2-gen/generate_codebook $(C2)/src/generate_codebook.c -lm
	cd $(C2)/src/codebook && G=$(abspath $(O))/c2-gen && \
	$$G/generate_codebook lsp_cb lsp1.txt lsp2.txt lsp3.txt lsp4.txt lsp5.txt lsp6.txt lsp7.txt lsp8.txt lsp9.txt lsp10.txt > $$G/codebook.c.part && \
	$$G/generate_codebook lsp_cbd dlsp1.txt dlsp2.txt dlsp3.txt dlsp4.txt dlsp5.txt dlsp6.txt dlsp7.txt dlsp8.txt dlsp9.txt dlsp10.txt > $$G/codebookd.c && \
	$$G/generate_codebook lsp_cbjmv lspjmv1.txt lspjmv2.txt lspjmv3.txt > $$G/codebookjmv.c && \
	$$G/generate_codebook ge_cb gecb.txt > $$G/codebookge.c && \
	$$G/generate_codebook newamp1vq_cb train_120_1.txt train_120_2.txt > $$G/codebooknewamp1.c && \
	$$G/generate_codebook newamp1_energy_cb newamp1_energy_q.txt > $$G/codebooknewamp1_energy.c && \
	$$G/generate_codebook newamp2vq_cb codes_450.txt > $$G/codebooknewamp2.c && \
	$$G/generate_codebook newamp2_energy_cb newamp2_energy_q.txt > $$G/codebooknewamp2_energy.c && \
	mv $$G/codebook.c.part $$G/codebook.c

C2_ARM_OBJ = $(addprefix $(O)/c2-arm/,$(C2_FILES:.c=.o) $(addsuffix .o,$(C2_BOOKS)))
C2_HOST_OBJ = $(addprefix $(O)/c2-host/,$(C2_FILES:.c=.o) $(addsuffix .o,$(C2_BOOKS)))
$(C2_ARM_OBJ) $(C2_HOST_OBJ): $(O)/c2-gen/codebook.c
$(addprefix $(O)/c2-arm/,$(C2_FILES:.c=.o)): $(O)/c2-arm/%.o: $(C2)/src/%.c
	@mkdir -p $(@D)
	$(ARM_CC) $(C2_CFLAGS) -c -o $@ $<
$(addprefix $(O)/c2-host/,$(C2_FILES:.c=.o)): $(O)/c2-host/%.o: $(C2)/src/%.c
	@mkdir -p $(@D)
	$(HOST_CC) $(C2_CFLAGS) -g -c -o $@ $<
$(addprefix $(O)/c2-arm/,$(addsuffix .o,$(C2_BOOKS))): $(O)/c2-arm/%.o: $(O)/c2-gen/codebook.c
	@mkdir -p $(@D)
	$(ARM_CC) $(C2_CFLAGS) -c -o $@ $(O)/c2-gen/$*.c
$(addprefix $(O)/c2-host/,$(addsuffix .o,$(C2_BOOKS))): $(O)/c2-host/%.o: $(O)/c2-gen/codebook.c
	@mkdir -p $(@D)
	$(HOST_CC) $(C2_CFLAGS) -g -c -o $@ $(O)/c2-gen/$*.c
$(C2)/src/%.c: $(C2)/src/codec2.h ;
$(O)/c2-arm/libcodec2.a: $(C2_ARM_OBJ)
	rm -f $@ && $(ARM_AR) rcs $@ $^
$(O)/c2-host/libcodec2.a: $(C2_HOST_OBJ)
	rm -f $@ && $(HOST_AR) rcs $@ $^
$(O)/LICENSE.codec2: $(C2)/src/codec2.h
	cp $(C2)/COPYING $@

C2_INC = -I$(C2)/src -I$(O)/c2-gen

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

$(O)/arm/$(APP)/$(APP): $(O)/c2-arm/libcodec2.a $(O)/gsm-arm/libgsm.a $(O)/LICENSE.codec2 $(O)/LICENSE.gsm
$(O)/arm/$(APP)/$(APP): CFLAGS += $(C2_INC) $(GSM_INC)
$(O)/arm/$(APP)/$(APP): LDLIBS += $(O)/c2-arm/libcodec2.a $(O)/gsm-arm/libgsm.a
# AllStarLink's token over https, with the SDK's mbedTLS, on the phone; the
# simulator's build has http:// only, for the test API, so it needs nothing the PC may not have
$(O)/arm/$(APP)/$(APP): CFLAGS += -DAS_TLS -DUBER_TLS
$(O)/arm/$(APP)/$(APP): LDLIBS += -lmbedtls -lmbedx509 -lmbedcrypto -lopus -lz
$(O)/host/$(APP)/$(APP): LDLIBS += -lopus -lz
$(O)/host/$(APP)/$(APP): $(O)/c2-host/libcodec2.a $(O)/gsm-host/libgsm.a $(O)/LICENSE.codec2 $(O)/LICENSE.gsm
$(O)/host/$(APP)/$(APP): CFLAGS += $(C2_INC) $(GSM_INC)
$(O)/host/$(APP)/$(APP): LDLIBS += $(O)/c2-host/libcodec2.a $(O)/gsm-host/libgsm.a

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
	@sed 's/@ASPORT@/4569/g; s/@ASAPI@/4580/g' tests/net/codeplug-as.json > $(O)/codeplug-as.json
	@sed 's/@PORT@/62031/; s/@YSFPORT@/42000/' tests/net/codeplug-ysf.json > $(O)/codeplug-ysf.json
	@sed 's/@PORT@/62031/; s/@YSFPORT@/42000/; s/@AMBEPORT@/2460/' tests/net/codeplug-amb.json > $(O)/codeplug-amb.json
	@sed 's/@PORT@/62031/; s/@DSXPORT@/30001/; s/@DSDPORT@/30051/' tests/net/codeplug-ds.json > $(O)/codeplug-ds.json
	@sed 's/@PORT@/62031/; s/@SDRPORT@/8073/' tests/net/codeplug-sdr.json > $(O)/codeplug-sdr.json
	@python3 tools/check-codeplug.py schema/example.json $(O)/codeplug-m17.json $(O)/codeplug-el.json $(O)/codeplug-el-proxy.json $(O)/codeplug-as.json $(O)/codeplug-ysf.json $(O)/codeplug-amb.json $(O)/codeplug-ds.json $(O)/codeplug-sdr.json; r=$$?; if [ $$r = 2 ]; then echo "check-schema: no jsonschema 4.18 or later, skipped"; elif [ $$r != 0 ]; then exit 1; fi

check: test-dmr test-ysf test-dstar test-m17 test-echolink test-allstar test-codeplug check-schema check-net
check-net: $(O)/host/$(APP)/$(APP) $(O)/host/tools/dmrmaster $(O)/host/tools/ysfrefl $(O)/host/tools/dsrefl $(O)/host/tools/m17refl $(O)/host/tools/elnode $(O)/host/tools/asnode
	sh tests/net/net-test.sh $(O) "$(SIM)"
all: tools
.PHONY: tools test-dmr test-ysf test-dstar test-m17 test-echolink test-allstar test-codeplug check-schema check-net

# the smoke test looks in an empty sysfs, not this PC's
export T48_SYS = $(abspath $(O))/nosys
