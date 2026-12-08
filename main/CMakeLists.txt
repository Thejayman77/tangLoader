idf_component_register(
    SRCS "library.c" "state.c" "state3.c" "statepv.c" "main.c" "jtag.c" "probe.c" "gowin.c" "spiflash.c" "storage.c" "ops.c" "net.c" "web.c" "shell.c" "sd.c" "cardfs.c" "menu.c" "usb.c" "volume.c" "osd.c" "save.c" "savefile.c" "picture.c" "pads.c" "turbo.c" "rominfo.c" "coreopt.c" "sysrom.c" "sysflow.c" "padaxis.c" "usbclass.c" "padlayout.c" "arcade.c" "arcinf.c" "bg.c" "gfx.c"
    INCLUDE_DIRS "."
    REQUIRES console esp_adc esp_driver_gpio hal esp_timer esp_rom nvs_flash esp_wifi esp_netif
             esp_event esp_http_server fatfs app_update esp_app_format
    EMBED_TXTFILES "web/index.html" "web/appearance.js"
)
