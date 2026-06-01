# Third-Party Firmware Notices: CYW43439

The files in this directory are vendor firmware blobs sourced from the
Raspberry Pi Pico SDK's `cyw43-driver`. They are NOT Thermoquad code and
are NOT covered by the SPDX-License-Identifier of this module's source
files.

## Blobs and provenance

| File | Type | Upstream source |
| --- | --- | --- |
| `43439A0-pico-sdk.bin` | CYW43439 WiFi firmware | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/` |
| `43439A0-pico-sdk.clm_blob` | CYW43439 CLM (regulatory) data | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/` |
| `bt_firmware_pico.hcd` | CYW43439 Bluetooth controller PatchRAM (BRCMcfg) | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/cyw43_btfw_43439.h` (converted to HCD format) |

Embedded version string of the WiFi blob:
`43439a0-roml/sdio-g-... Version: 7.95.61 (abcd531 CY) ... Date: Wed 2023-01-11`.

BT blob carries `BRCMcfgS` header confirming Broadcom/Cypress PatchRAM format.

## Governing licenses

The cyw43-driver project distributes all three blobs under two files,
both copied unmodified into this directory:

- `LICENSE.cyw43-driver` (George Robotics Pty Ltd, the cyw43-driver
  upstream). **Note the restriction in clause 3:** redistribution, use,
  or modification is permitted "solely for personal benefit and not for
  any commercial purpose or for monetary gain." Anyone shipping or
  vending this module must read that file in full before redistributing
  the blobs.
- `LICENSE.cyw43-driver.RP` (Raspberry Pi, additional terms layered on
  top of the above).

Both license files apply to all three blobs in this directory.

## How to refresh these blobs

These files were extracted from pico-sdk 2.2.0. To update from a newer
SDK:

1. Locate a newer `pico-sdk` checkout with `lib/cyw43-driver/firmware/`
   populated.
2. Re-derive `43439A0-pico-sdk.bin` and `43439A0-pico-sdk.clm_blob`
   from the combined header file (see `firmware/README.md` in the
   cyw43-driver source for the format).
3. Re-derive `bt_firmware_pico.hcd` from `cyw43_btfw_43439.h` (records
   format described in the same README).
4. Copy the upstream `LICENSE` and `LICENSE.RP` into this directory
   with the same `LICENSE.cyw43-driver*` names, overwriting if changed.
5. Update this file's blob version strings and the pico-sdk version in
   the table above.
