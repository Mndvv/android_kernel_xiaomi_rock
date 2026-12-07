# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_POWER_RESET)	+= reset/
obj-$(CONFIG_POWER_SUPPLY)	+= supply/

# Vendor charger framework API (charger_class.c) on top of the upstream core.
ccflags-$(CONFIG_MTK_CHARGER) += -I$(srctree)/drivers/power/supply-rock
obj-$(CONFIG_MTK_CHARGER) += supply-rock/charger_class.o supply-rock/adapter_class.o
