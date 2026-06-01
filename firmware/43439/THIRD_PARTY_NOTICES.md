# Third-Party Firmware Notices: CYW43439

The files in this directory are vendor firmware blobs sourced from the
Raspberry Pi Pico SDK's `cyw43-driver`. They are NOT Thermoquad code and
are NOT covered by the SPDX-License-Identifier of this module's source
files. The blobs carry their own licensing terms, included in this
directory verbatim from upstream.

## Blobs and provenance

| File | Type | Upstream source |
| --- | --- | --- |
| `43439A0-pico-sdk.bin` | CYW43439 WiFi firmware | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/` |
| `43439A0-pico-sdk.clm_blob` | CYW43439 CLM (regulatory) data | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/` |
| `bt_firmware_pico.hcd` | CYW43439 Bluetooth controller PatchRAM (BRCMcfg) | pico-sdk 2.2.0, `lib/cyw43-driver/firmware/cyw43_btfw_43439.h` (converted to HCD format) |

Embedded version string of the WiFi blob:
`43439a0-roml/sdio-g-... Version: 7.95.61 (abcd531 CY) ... Date: Wed 2023-01-11`.

The BT blob carries the `BRCMcfgS` header confirming Broadcom/Cypress
PatchRAM format.

## Governing licenses

The `cyw43-driver` upstream distributes these blobs under a **dual
license**: you choose which one you operate under. Both files are
included unmodified in this directory.

### Option A: `LICENSE.cyw43-driver.RP` (Raspberry Pi terms)

Permissive redistribution and use, **subject to a hardware restriction**:

> "The software can only be used and redistributed in conjunction with
> RP2040 or any other semiconductor device produced by the Licensor."

In practice this means the firmware blobs may be used (including in
commercial products) when the host system uses Raspberry Pi silicon or
a Raspberry Pi wireless module. See the "Host platform requirements"
section below for what qualifies.

### Option B: `LICENSE.cyw43-driver` (George Robotics terms)

Permissive redistribution and use, **subject to a use restriction**:

> "Any redistribution, use, or modification in source or binary form
> is done solely for personal benefit and not for any commercial
> purpose or for monetary gain."

> "For commercial licensing options please email contact@georgerobotics.com.au"

In practice this is the path to use the blobs on non-Raspberry-Pi
silicon for personal projects only. Commercial use under Option B
requires contacting George Robotics for a paid commercial license.

## Host platform requirements

The choice of host platform determines which license option is
available and therefore whether commercial use is permitted.

| Host platform | Eligible license | Commercial use without further action |
| --- | --- | --- |
| Raspberry Pi RP2040 (Pico W, custom boards) | Option A | Yes |
| Raspberry Pi RP2350 / RP2354 family (Pico 2 W, Hades, Block, Luna, auto-damper) | Option A | Yes |
| Third-party MCU (ESP32, STM32, nRF, etc.) **with the Raspberry Pi Radio Module 2 (RM2, part `RMC20452T`)** | Option A | Yes (the RM2 is a Raspberry Pi product containing the CYW43439; this is the intended scaling path Raspberry Pi documents in the RM2 Product Brief). See note below. |
| Third-party MCU with a bare CYW43439 or any non-Raspberry-Pi CYW43439 module | Option B only | No - personal use only, or contact George Robotics for a commercial license |

Note on RM2 + non-Raspberry-Pi host: The `LICENSE.cyw43-driver.RP`
language ties the grant to "semiconductor device produced by the
Licensor [Raspberry Pi]." Raspberry Pi sells the RM2 as their
semiconductor product; using it with a non-Raspberry-Pi host MCU is a
reasonable reading of the grant, but it is not the most conservative
one. Anyone planning a commercial product that pairs RM2 with a
non-Raspberry-Pi host should confirm this interpretation in writing
with Raspberry Pi before shipping.

## Porting guidance: building auto-damper (or similar) on a non-Raspberry-Pi MCU

This Thermoquad module ships the cyw43-driver blobs and a BT HCI
shared-bus driver targeting the CYW43439. If you want to build the
auto-damper firmware (or any product using this module) on a
non-Raspberry-Pi MCU such as an ESP32, you have two options:

1. **Use a Raspberry Pi Radio Module 2 (RM2, `RMC20452T`)** as the
   wireless front end. This keeps you under Option A and preserves
   commercial use rights, subject to the RM2-with-non-RPi-host note
   above. The auto-damper's CYW43439-specific code paths in this
   module are expected to work with the RM2 since it packages the same
   silicon, though SPI bus wiring and pin assignments will need to be
   adapted for your host MCU.

2. **Use a different driver and firmware** appropriate to the wireless
   chip on your chosen platform (for example, the ESP-IDF stack on an
   ESP32 with its integrated radio). This module's blobs cannot be
   relicensed and the personal-use restriction of Option B makes them
   unsuitable for a commercial non-RPi build.

A bare CYW43439 chip soldered onto a non-Raspberry-Pi board is
explicitly not Option A territory.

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
