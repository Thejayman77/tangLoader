# Stub app for the Tang Nano 20K's onboard BL616, flashed at 0x40000.
# Sipeed's Partner firmware at 0x0 starts it when no PC USB is present at boot.
SDK_DEMO_PATH ?= $(abspath .)
BL_SDK_BASE ?= $(HOME)/bouffalo/bouffalo_sdk
export BL_SDK_BASE
CHIP ?= bl616
BOARD ?= bl616dk
CROSS_COMPILE ?= riscv64-unknown-elf-
include $(BL_SDK_BASE)/project.build
