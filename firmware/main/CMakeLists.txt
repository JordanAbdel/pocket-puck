idf_component_register(
    SRCS "main.c" "app.c" "audio.c" "bringup.c" "buttons.c" "character.c" "chats.c" "display.c" "gpt.c" "pages.c"
         "pmu.c" "settings.c" "speech.c" "tts.c" "ui.c" "wifi.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_driver_gpio esp_driver_i2c
                  esp_driver_usb_serial_jtag freertos esp_http_client esp_timer mbedtls)

# tts.c drives Pico itself: the component's own task cannot stop in the middle of a sentence.
idf_component_get_property(pico_dir jmattsson__picotts COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${pico_dir}" "${pico_dir}/pico/lib")

# Pico predates this compiler's stricter warnings.
idf_component_get_property(pico_lib jmattsson__picotts COMPONENT_LIB)
target_compile_options(${pico_lib} PRIVATE -Wno-error)
