# SPDX-License-Identifier: GPL-3.0-only
#
# Build libmis2008_mipi.so for Xiaoyi FH8632V2 (V100 ISP + SmartSens/IMAGEDIGIT MIS2008).
# Headers and common sensor helpers come from OpenIPC/openfullhan (fh8852v100).

CROSS_COMPILE ?= $(HOME)/fh8632_openipc/toolchain/bin/arm-openipc-linux-musleabi-
ifeq ($(origin CC),default)
CC            := $(CROSS_COMPILE)gcc
endif
STRIP         ?= $(CROSS_COMPILE)strip
OPENFULLHAN   ?= $(HOME)/fh8632_openipc/openfullhan

SENSOR  := mis2008_mipi
FAMILY  := fh8852v100
INC     := $(OPENFULLHAN)/libraries/include/$(FAMILY)
COMMON  := $(OPENFULLHAN)/libraries/sensor/$(FAMILY)/common

CFLAGS  += -O2 -fPIC -Wall -Wextra -Wno-unused-parameter -DISP -DARMLIB -DOS_LINUX \
           -I$(INC) -I$(INC)/isp -I$(INC)/isp_ext -I$(INC)/mipi -I$(COMMON)
LDFLAGS += -shared -Wl,-soname,lib$(SENSOR).so

SRCS    := mis2008_mipi.c mis2008_mipi_param.c \
           $(COMMON)/sensor_ops.c $(COMMON)/sensor_api.c $(COMMON)/clock_ops.c

.PHONY: all clean

all: lib$(SENSOR).so

lib$(SENSOR).so: $(SRCS) mis2008_mipi.h
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $@
	$(STRIP) --strip-unneeded $@

clean:
	rm -f lib$(SENSOR).so
