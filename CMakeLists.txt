# Copyright (c) 2026 Thermoquad
# SPDX-License-Identifier: Apache-2.0
#
# CYW43439 BT shared-bus module: patches WHD for concurrent WiFi+BT,
# provides Pico SDK BT-aware firmware blobs, and compiles the BT HCI
# driver. Works with stock Zephyr — no Zephyr fork required.
#
# At configure time, patched WHD source files and firmware blobs are
# copied over the originals in hal_infineon's source tree.

if(CONFIG_ZEPHYR_CYW43_BT)

  set(MODULE_DIR ${CMAKE_CURRENT_LIST_DIR})
  set(hal_wifi_dir ${ZEPHYR_HAL_INFINEON_MODULE_DIR}/whd-expansion)
  set(hal_blobs_dir ${ZEPHYR_HAL_INFINEON_MODULE_DIR}/zephyr/blobs/img/whd/resources)

  # --- Patch WHD source files ---
  file(COPY_FILE
    ${MODULE_DIR}/whd/patches/whd_bus_common.c
    ${hal_wifi_dir}/WHD/COMMON/src/whd_bus_common.c)

  file(COPY_FILE
    ${MODULE_DIR}/whd/patches/whd_bus_spi_protocol.c
    ${hal_wifi_dir}/WHD/COMPONENT_WIFI5/src/bus_protocols/whd_bus_spi_protocol.c)

  file(COPY_FILE
    ${MODULE_DIR}/whd/patches/whd_chip.c
    ${hal_wifi_dir}/WHD/COMPONENT_WIFI5/src/whd_chip.c)

  # --- Firmware blobs (Pico SDK BT-aware) ---
  file(COPY_FILE
    ${MODULE_DIR}/firmware/43439/43439A0-pico-sdk.bin
    ${hal_blobs_dir}/firmware/COMPONENT_43439/43439A0.bin)

  file(COPY_FILE
    ${MODULE_DIR}/firmware/43439/43439A0-pico-sdk.clm_blob
    ${hal_blobs_dir}/clm/COMPONENT_43439/COMPONENT_MURATA-1YN/43439A0.clm_blob)

  file(COPY_FILE
    ${MODULE_DIR}/firmware/43439/43439A0-pico-sdk.clm_blob
    ${hal_blobs_dir}/clm/COMPONENT_43439/COMPONENT_CYW943439M2IPA1/43439A0.clm_blob)

  # --- NVRAM override for Pico W/2W ---
  if(CONFIG_ZEPHYR_CYW43_BT_PICO_W_NVRAM)
    file(COPY_FILE
      ${MODULE_DIR}/nvram/43439/cyfmac43439-pico-w.txt
      ${hal_wifi_dir}/WHD/COMPONENT_WIFI5/resources/nvram/COMPONENT_43439/COMPONENT_MURATA-1YN/cyfmac43439-1YN.txt)
  endif()

endif()

# --- BT HCI shared-bus driver ---
if(CONFIG_BT_CYW43_SBUS)
  zephyr_library()

  zephyr_library_sources(
    ${CMAKE_CURRENT_LIST_DIR}/drivers/bluetooth/hci/hci_cyw43_sbus.c
    ${CMAKE_CURRENT_LIST_DIR}/drivers/bluetooth/hci/bt_fw_controller.c
  )

  # Generate BT firmware include from Pico SDK HCD blob
  set(blob_hcd_file ${CMAKE_CURRENT_LIST_DIR}/firmware/43439/bt_firmware_pico.hcd)
  set(blob_gen_inc_file ${ZEPHYR_BINARY_DIR}/include/generated/bt_firmware.hcd.inc)

  if(EXISTS ${blob_hcd_file})
    generate_inc_file_for_target(app ${blob_hcd_file} ${blob_gen_inc_file})
  else()
    message(WARNING "BT firmware HCD file not found: ${blob_hcd_file}")
  endif()
endif()
