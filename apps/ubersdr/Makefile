# SPDX-License-Identifier: AGPL-3.0-or-later
APP = ubersdr
SRC = main.c ui.c instances.c audio.c
CFLAGS = -O2 -pthread
LDLIBS = -pthread -lz
# the receiver, the spectrum store, the waterfall and the tuner, shared with
# the Radio app (lib/sdr)
include ../../lib/sdr/sdr.mk
include $(T48_SDK)/share/t48/app.mk

# https:// and wss:// on the phone, with the SDK's mbedTLS; the simulator's
# build has file:// and plain http/ws, so it needs nothing the PC may not have.
$(O)/arm/$(APP)/$(APP): CFLAGS += -DUBER_TLS
$(O)/arm/$(APP)/$(APP): LDLIBS += -lmbedtls -lmbedx509 -lmbedcrypto -lopus
$(O)/host/$(APP)/$(APP): CFLAGS += -DUBER_HOST
$(O)/host/$(APP)/$(APP): LDLIBS += -lopus


# The tests need the stub server; run the T48S and T46S scripts against it.
# (This is the app's own check, so app.mk's generic loop finds no tests/*.script
# and has nothing to do.)
# the app data, the settings and the state live apart, so the app's cache is
# not mistaken for a settings change while a test runs
SIM2 = $(T48_SDK)/bin/t48-sim --apps $(O)/host --data $(O)/data --config $(O)/conf --state $(O)/state

check: $(O)/host/$(APP)/$(APP)
	@rm -f tests/messages.log tests/stub.pid
	@(python3 tests/stub.py >/dev/null 2>&1 & echo $$! > tests/stub.pid)
	@sleep 1
	@for t in tests/full/*.script; do echo "== $$t"; rm -rf $(O)/data $(O)/conf $(O)/state; mkdir -p $(O)/conf/apps; \
		cp tests/$(APP).conf $(O)/conf/apps/; $(SIM2) --app $(APP) --script $$t || { kill `cat tests/stub.pid` 2>/dev/null; exit 1; }; done
	@for t in tests/small/*.script; do echo "== $$t"; rm -rf $(O)/data $(O)/conf $(O)/state; mkdir -p $(O)/conf/apps; \
		cp tests/$(APP).conf $(O)/conf/apps/; $(SIM2) --model t46s --app $(APP) --script $$t || { kill `cat tests/stub.pid` 2>/dev/null; exit 1; }; done
	@kill `cat tests/stub.pid` 2>/dev/null || true
	@rm -f tests/stub.pid

.PHONY: check
