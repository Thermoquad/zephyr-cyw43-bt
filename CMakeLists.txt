# Copyright (c) 2026 Thermoquad
# SPDX-License-Identifier: Apache-2.0
#
# CYW43439 BT shared-bus module: patches WHD for concurrent WiFi+BT,
# provides Pico SDK BT-aware firmware blobs, and compiles the BT HCI
# driver. Works with stock Zephyr — no Zephyr fork required.
#
# This module processes before hal_infineon (west manifest order), so
# cmake_language(DEFER) is used to patch the WHD library target after
# it exists. No files in hal_infineon are modified on disk.

if(CONFIG_ZEPHYR_CYW43_BT)

  # Cache paths for the deferred function
  set(_CYW43_BT_MODULE_DIR ${CMAKE_CURRENT_LIST_DIR} CACHE INTERNAL "")
  set(_CYW43_BT_HAL_DIR ${ZEPHYR_HAL_INFINEON_MODULE_DIR} CACHE INTERNAL "")

  function(_cyw43_bt_patch_whd)
    set(mod ${_CYW43_BT_MODULE_DIR})
    set(hal ${_CYW43_BT_HAL_DIR}/whd-expansion)

    # The WHD sources land in whichever library ZEPHYR_CURRENT_LIBRARY
    # pointed to when whd-expansion/CMakeLists.txt ran. Scan to find it.
    set(_whd_test_src ${hal}/WHD/COMMON/src/whd_bus_common.c)
    set(_whd_lib "")
    foreach(_dir ${CMAKE_SOURCE_DIR} ${ZEPHYR_BASE})
      get_property(_targets DIRECTORY ${_dir} PROPERTY BUILDSYSTEM_TARGETS)
      foreach(_tgt ${_targets})
        get_target_property(_type ${_tgt} TYPE)
        if(_type STREQUAL "STATIC_LIBRARY")
          get_target_property(_srcs ${_tgt} SOURCES)
          if(_srcs)
            list(FIND _srcs ${_whd_test_src} _idx)
            if(NOT _idx EQUAL -1)
              set(_whd_lib ${_tgt})
              break()
            endif()
          endif()
        endif()
      endforeach()
      if(_whd_lib)
        break()
      endif()
    endforeach()

    if(NOT _whd_lib)
      message(FATAL_ERROR "CYW43-BT: Could not find library containing WHD sources")
    endif()

    # --- Replace 3 WHD sources ---
    get_target_property(_srcs ${_whd_lib} SOURCES)
    list(REMOVE_ITEM _srcs
      ${hal}/WHD/COMMON/src/whd_bus_common.c
      ${hal}/WHD/COMPONENT_WIFI5/src/whd_chip.c
      ${hal}/WHD/COMPONENT_WIFI5/src/bus_protocols/whd_bus_spi_protocol.c
    )
    set_property(TARGET ${_whd_lib} PROPERTY SOURCES ${_srcs})
    target_sources(${_whd_lib} PRIVATE
      ${mod}/whd/patches/whd_bus_common.c
      ${mod}/whd/patches/whd_bus_spi_protocol.c
      ${mod}/whd/patches/whd_chip.c
    )

    # --- Override firmware/CLM/NVRAM compile definitions ---
    get_target_property(_defs zephyr_interface INTERFACE_COMPILE_DEFINITIONS)
    list(FILTER _defs EXCLUDE REGEX "^FW_IMAGE_NAME=")
    list(FILTER _defs EXCLUDE REGEX "^FW_IMAGE_SIZE=")
    list(FILTER _defs EXCLUDE REGEX "^CLM_IMAGE_NAME=")
    list(FILTER _defs EXCLUDE REGEX "^CLM_IMAGE_SIZE=")
    list(FILTER _defs EXCLUDE REGEX "^NVRAM_IMAGE_NAME=")
    list(FILTER _defs EXCLUDE REGEX "^NVRAM_IMAGE_SIZE=")
    set_property(TARGET zephyr_interface PROPERTY INTERFACE_COMPILE_DEFINITIONS ${_defs})

    set(_fw ${mod}/firmware/43439/43439A0-pico-sdk.bin)
    set(_clm ${mod}/firmware/43439/43439A0-pico-sdk.clm_blob)
    if(CONFIG_ZEPHYR_CYW43_BT_PICO_W_NVRAM)
      set(_nvram ${mod}/nvram/43439/cyfmac43439-pico-w.txt)
    else()
      set(_nvram ${hal}/WHD/COMPONENT_WIFI5/resources/nvram/COMPONENT_43439/COMPONENT_MURATA-1YN/cyfmac43439-1YN.txt)
    endif()

    file(SIZE ${_fw} _fw_size)
    file(SIZE ${_clm} _clm_size)
    file(SIZE ${_nvram} _nvram_size)

    zephyr_compile_definitions(FW_IMAGE_NAME="${_fw}")
    zephyr_compile_definitions(FW_IMAGE_SIZE=${_fw_size})
    zephyr_compile_definitions(CLM_IMAGE_NAME="${_clm}")
    zephyr_compile_definitions(CLM_IMAGE_SIZE=${_clm_size})
    zephyr_compile_definitions(NVRAM_IMAGE_NAME="${_nvram}")
    zephyr_compile_definitions(NVRAM_IMAGE_SIZE=${_nvram_size})
  endfunction()

  cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL _cyw43_bt_patch_whd)

endif()

# --- BT HCI shared-bus driver ---
if(CONFIG_BT_CYW43_SBUS)
  zephyr_library()

  zephyr_library_sources(
    ${CMAKE_CURRENT_LIST_DIR}/drivers/bluetooth/hci/hci_cyw43_sbus.c
    ${CMAKE_CURRENT_LIST_DIR}/drivers/bluetooth/hci/bt_fw_controller.c
  )

  set(blob_hcd_file ${CMAKE_CURRENT_LIST_DIR}/firmware/43439/bt_firmware_pico.hcd)
  set(blob_gen_inc_file ${ZEPHYR_BINARY_DIR}/include/generated/bt_firmware.hcd.inc)

  if(EXISTS ${blob_hcd_file})
    generate_inc_file_for_target(app ${blob_hcd_file} ${blob_gen_inc_file})
  else()
    message(WARNING "BT firmware HCD file not found: ${blob_hcd_file}")
  endif()
endif()
