# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_POWER_RESET)	+= reset/
obj-$(CONFIG_POWER_SUPPLY)	+= supply/

# Vendor charger framework API (charger_class.c) on top of the upstream core.
ccflags-$(CONFIG_MTK_CHARGER) += -I$(srctree)/drivers/power/supply-rock
# The vendor Makefile in supply-rock/ owns charger_class, adapter_class and the
# mtk_charger/battery modules; descend into it instead of naming objects here.
obj-$(CONFIG_MTK_CHARGER) += supply-rock/
