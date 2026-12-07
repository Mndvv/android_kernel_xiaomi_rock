# SPDX-License-Identifier: GPL-2.0
subdir-ccflags-y += -I$(srctree)/drivers/misc/mediatek/audio_ipi/include
# platform driver
snd-soc-mtk-common-objs := mtk-afe-platform-driver.o mtk-afe-fe-dai.o mtk-dsp-sof-common.o mtk-soundcard-driver.o mtk-sp-pcm-ops.o mtk-afe-debug.o mtk-sram-manager.o mtk-mmap-ion.o
obj-$(CONFIG_SND_SOC_MEDIATEK) += snd-soc-mtk-common.o

obj-$(CONFIG_SND_SOC_MTK_BTCVSD) += mtk-btcvsd.o
subdir-ccflags-y += -I$(srctree)/drivers/misc/mediatek/adsp/include

# functions for external modules
obj-m += mtk-afe-external.o

# speaker dynamic detect
obj-m += mtk-sp-spk-amp.o
