# SPDX-License-Identifier: GPL-3.0-only
CROSS_COMPILE ?= $(HOME)/fh8632_openipc/toolchain/bin/arm-openipc-linux-musleabi-
ifeq ($(origin CC),default)
CC            := $(CROSS_COMPILE)gcc
endif
STRIP         ?= $(CROSS_COMPILE)strip
INCDIR        ?= $(HOME)/fh8632_openipc/openfullhan/libraries/include/fh8852v100
SDKLIB        ?= $(HOME)/fh8632_openipc/image_work/r2/usr/lib

CFLAGS  = -O2 -fPIC -Wall -Wextra -Wno-unused-parameter -I$(INCDIR)
LDFLAGS = -shared

.PHONY: all clean

all: libisp.so libispcore.so libmipi.so

libisp.so: libisp_fh8632v1.c
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-soname,libisp.so -o $@ $< -L$(SDKLIB) -lvmm -lm -lpthread
	$(STRIP) --strip-unneeded $@

libispcore.so: libispcore_stub.c
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-soname,libispcore.so -o $@ $<
	$(STRIP) --strip-unneeded $@

libmipi.so: libmipi_fh8632v1.c
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-soname,libmipi.so -o $@ $<
	$(STRIP) --strip-unneeded $@

clean:
	rm -f libisp.so libispcore.so libmipi.so
