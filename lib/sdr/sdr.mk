# SPDX-License-Identifier: AGPL-3.0-or-later
# The SDR library (sdr.h) in an app's build: include this before app.mk.
#   include ../../lib/sdr/sdr.mk
# It needs libopus and zlib (LDLIBS += -lopus -lz); for https:// and wss://
# on the phone, -DUBER_TLS and the SDK's mbedTLS on the phone's target, as
# the UberSDR and Radio apps' Makefiles show.
SDR_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
SDR_SRC := $(addprefix $(SDR_DIR),sdr.c spectrum.c waterfall.c tune.c ubersdr.c ubersdr_spectrum.c ubersdr_list.c http.c ws.c)
SRC += $(SDR_SRC)
CFLAGS += -I$(SDR_DIR)
