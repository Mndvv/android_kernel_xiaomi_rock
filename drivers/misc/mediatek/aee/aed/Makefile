#
# Copyright (C) 2015 MediaTek Inc.
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License version 2 as
# published by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#

ifeq ($(CONFIG_MTK_GCOV_KERNEL),y)
GCOV_PROFILE := y
endif

obj-$(CONFIG_MTK_AEE_AED)	+= aee_aed.o
aee_aed-y	+= \
	aed-main.o \
	aed-debug.o \
	aee-common.o \
	slog.o \
	reboot-reason.o

# aee_rs uses aed-only helpers (aee_get_mode); it is part of the AED stack, which
# this port leaves disabled. Debug interface only.
obj-$(CONFIG_MTK_AEE_AED)	+= aee_rs.o
