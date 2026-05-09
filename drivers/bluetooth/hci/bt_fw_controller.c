/*
 * Copyright (c) 2026 Thermoquad
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

const uint8_t brcm_patchram_format = 0x01;

const uint8_t brcm_patchram_buf[] = {
#if __has_include(<bt_firmware.hcd.inc>)
#include <bt_firmware.hcd.inc>
#endif
};

const int brcm_patch_ram_length = sizeof(brcm_patchram_buf);
