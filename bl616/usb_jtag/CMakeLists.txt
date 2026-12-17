cmake_minimum_required(VERSION 3.15)
# Same configuration style as bl616_dirtyjtag (MIT), which runs from this slot.
set(CONFIG_CHERRYUSB 1)
set(CONFIG_CHERRYUSB_DEVICE 1)
find_package(bouffalo_sdk REQUIRED HINTS $ENV{BL_SDK_BASE})
sdk_add_include_directories(.)
sdk_add_compile_definitions(-DCONFIG_USB_HS)
sdk_set_main_file(main.c)
project(usb_jtag)
