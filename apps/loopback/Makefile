# SPDX-License-Identifier: AGPL-3.0-or-later
APP = loopback
SRC = loopback.c
include $(T48_SDK)/share/t48/app.mk

# with a stand-in adapter: a pseudo-terminal that sends back what it is sent
check: check-loop
check-loop: $(O)/host/$(APP)/$(APP)
	sh tests/loop/loop-test.sh $(O) "$(SIM)"
.PHONY: check-loop

# the tests without an adapter look in an empty sysfs, not this PC's
export T48_SYS = $(abspath $(O))/nosys
