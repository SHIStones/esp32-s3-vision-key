idf_component_register(
    SRCS "main.c" "camera.c" "stream_server.c"
         "config_store.c" "ble_hid_kbd.c" "serial_protocol.c"
         "esp_hid_gap.c" "llmnr.c" "detect_task.cpp" "discovery.c" "status_led.c" "log_ring.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_cam esp_driver_i2c esp_driver_gpio
                  esp_psram nvs_flash esp_http_server
                  esp_wifi esp_netif esp_event esp_timer mdns
                  esp_hid cjson esp-dl human_face_detect pedestrian_detect
                  esp_driver_usb_serial_jtag)

