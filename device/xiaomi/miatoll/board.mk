# The family name belongs to the loader. Each selection has its own fastboot product.
include device/common/HakiOSConfig.mk

TARGET_BOARD_PLATFORM := atoll
TARGET_BOOTLOADER_BOARD_NAME := miatoll
TARGET_SOC := sm7125
TARGET_DEVICE_DIR := device/xiaomi/miatoll
TARGET_DEFAULT_DEFCONFIG := phone_first
BOARD_BOOTIMG_HEADER_VERSION := 1
BOARD_KERNEL_PAGESIZE := 2048
BOARD_FRAMEBUFFER_BASE := 0x9C000000
BOARD_DISPLAY_WIDTH := 1080
BOARD_DISPLAY_HEIGHT := 2400
BOARD_USES_ARCTURUS_ENGINE := false
