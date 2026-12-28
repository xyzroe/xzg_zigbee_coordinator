# xzg_radio_component (was xzg_zigbee_coordinator): radio detection / firmware flashing and the local Zigbee coordinator (host-side stack for TI Z-Stack, Silicon Labs EZSP and ZBOSS NCP radios).
# Nothing is compiled unless CONFIG_XZG_ZIGBEE_RADIO (radio tools) or CONFIG_XZG_ZIGBEE (coordinator) is set; the headers in include/ are always exported.
# CONFIG_XZG_ZIGBEE_RADIO alone (selected by XZG_ZIGBEE) builds only the radio helpers (include/zb_radio.h).
# The only symbol the host application provides is the optional zb_sse_send (see include/xzg_zigbee_port.h).
set(zb_srcs)
if(CONFIG_XZG_ZIGBEE_RADIO)
    # radio helpers + the pure codecs they share with the adapters (MT, ZBOSS frames; ASH is header-only)
    list(APPEND zb_srcs "radio/zb_radio.c" "radio/zb_radio_ezsp.c" "radio/zb_radio_detect.c" "radio/zb_radio_fw.c" "adapter/mt.c" "adapter/zboss_frame.c")
    if(CONFIG_XZG_ZIGBEE_RADIO_FLASH)
        # firmware flashing of the radio (include/zb_flash.h): dispatcher + TI BSL / Gecko XMODEM / Espressif ROM engines
        list(APPEND zb_srcs "radio/zb_flash.c" "radio/zb_flash_ti.c" "radio/zb_flash_gecko.c" "radio/zb_flash_esp.c")
    endif()
endif()
if(CONFIG_XZG_ZIGBEE)
    list(APPEND zb_srcs
        # core + glue
        "src/zb_core.c" "src/zb_glue.c" "src/zb_diag.c" "src/zb_attrs.c" "src/zb_avail.c"
        "core/devdb.c" "core/groups.c" "core/interview.c" "core/zdo.c" "core/zclf.c" "core/network.c"
        "core/zb_trace.c" "core/zb_port_esp.c" "core/ota_hdr.c" "core/ota.c"
        # transports and radio adapters (Z-Stack MT, EZSP over ASH, ZBOSS NCP)
        "transport/zb_tcp.c" "transport/zb_uart.c"
        "adapter/zstack.c" "adapter/ezsp.c" "adapter/ash.c" "adapter/zboss.c"
        # device library client
        "library/libclient.c" "library/zb_fmt.c" "library/zb_blob.c" "library/zb_lru.c" "library/zb_homed.c" "library/zb_homed_tab.c"
        # REST API
        "api/zb_http.c"
        # ZCL, property/action handlers, MQTT, discovery (Home Assistant, HOMEd)
        "zcl/zcl.c" "zcl/zcl_names.c" "handlers/handlers.c" "handlers/properties_common.c" "handlers/properties_tuya.c"
        "handlers/properties_lumi.c" "handlers/actions_common.c" "handlers/actions_tuya.c" "handlers/actions_lumi.c"
        "handlers/properties_ptvo.c" "handlers/actions_ptvo.c" "handlers/properties_other.c" "handlers/actions_other.c" "handlers/custom.c"
        "mqtt/zb_mqtt.c" "mqtt/disc_ha.c" "mqtt/disc_homed.c")
endif()
idf_component_register(
    SRCS ${zb_srcs}
    WHOLE_ARCHIVE # weak hooks (zb_glue.c, handlers) must be linked although nothing references them strongly
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src" "adapter" "radio" "core" "transport" "zcl" "handlers"
    REQUIRES esp_common esp_http_server espressif__cjson
    PRIV_REQUIRES esp_timer esp_http_client esp_driver_uart lwip mbedtls nvs_flash)
