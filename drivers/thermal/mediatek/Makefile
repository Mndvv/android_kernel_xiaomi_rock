ccflags-y += -I$(srctree)/drivers/gpu/mediatek/gpufreq/v2/include/
obj-$(CONFIG_MTK_SOC_THERMAL)	+= auxadc_thermal.o
obj-$(CONFIG_MTK_LVTS_THERMAL)	+= lvts_thermal.o

obj-$(CONFIG_MTK_SOC_THERMAL)	+= soc_temp.o
obj-$(CONFIG_MTK_SOC_THERMAL_LVTS)	+= soc_temp_lvts.o
obj-$(CONFIG_MTK_PMIC_THERMAL) += pmic_temp.o
md_cooling_all-y 		+= md_cooling.o
md_cooling_all-$(CONFIG_DEBUG_FS) += md_cooling_debugfs.o
obj-$(CONFIG_MTK_MD_THERMAL) += md_cooling_all.o

ccflags-y += -I$(srctree)/drivers/misc/mediatek/include/mt-plat
obj-$(CONFIG_MTK_CHARGER_THERMAL) += charger_cooling.o
obj-$(CONFIG_MTK_BACKLIGHT_THERMAL) += backlight_cooling.o
obj-$(CONFIG_MTK_THERMAL_TRACE) += thermal_trace.o
obj-$(CONFIG_MTK_THERMAL_IPI)	+= thermal_ipi.o
obj-$(CONFIG_MTK_THERMAL_INTERFACE)	+= thermal_interface.o
obj-$(CONFIG_MTK_THERMAL_JATM)	+= thermal_jatm.o
obj-$(CONFIG_MTK_BOARD_THERMAL)	+= board_temp.o
obj-m += hq_thermal_message.o
obj-m += hq_blk_temp.o
obj-m += hq_fl_temp.o
obj-m += hq_CPU_temp.o
obj-m += hq_charge_temp.o
