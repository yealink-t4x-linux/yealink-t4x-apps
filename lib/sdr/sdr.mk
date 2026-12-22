# SPDX-License-Identifier: AGPL-3.0-or-later
# The SDR library (sdr.h) in an app's build: include this before app.mk.
#   include ../../lib/sdr/sdr.mk
# It needs libopus and zlib (LDLIBS += -lopus -lz). https:// and wss:// go
# through the firmware's TLS helper (app API 12), so no TLS library is linked.
SDR_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
SDR_SRC := $(addprefix $(SDR_DIR),sdr.c spectrum.c waterfall.c tune.c ubersdr.c ubersdr_spectrum.c ubersdr_list.c http.c ws.c)
SRC += $(SDR_SRC)
CFLAGS += -I$(SDR_DIR)
