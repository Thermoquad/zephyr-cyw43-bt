# Copyright (c) 2026 Thermoquad
# SPDX-License-Identifier: Apache-2.0
#
# CYW43439 BT shared-bus module: patches WHD for concurrent WiFi+BT
# and provides Pico SDK BT-aware firmware blobs.
#
# At configure time, this module copies patched WHD source files and
# Pico SDK firmware blobs over the originals in hal_infineon's source
# tree. hal_infineon's CMakeLists.txt then compiles the patched files
# normally. All patches are gated by CONFIG_BT_CYW43_SBUS.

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
