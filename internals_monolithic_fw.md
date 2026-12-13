# Monolithic Firmware

## Overview

- The bootloader and firmware are compiled and linked into a single image.
- The device supports normal operation mode and Device Firmware Upgrade (DFU) mode.
- The SAMD51 runs firmware from Bank A and writes downloads to Bank B. Each bank is
  128 KiB, with 16 KiB reserved for SmartEEPROM (SEEPROM). The remaining 112 KiB in
  Bank B is available for downloads. SEEPROM contents survive a Bank Swap Reset
  (BKSWRST).

## `dfu-util` slots

DFU exposes one download slot, **slot 0**, at the start of Bank B (`0x20000`). Both image
types use that same flash region and replace any Lua ROM image already there. DFU
identifies a Lua ROM image by its RIOT signature.

- A **Lua ROM image** is the complete keymap file. It has a 1 KiB RIOT header followed
  by a payload of native Lua objects. If validation succeeds, the firmware in Bank A
  loads the new keymap from slot 0 and resumes normal operation without rebooting.
  See the [Lua ROM image format][rom-image-format].
- A **firmware image** is headerless and starts at the same slot address. BKSWRST
  swaps the banks and reboots into the new firmware, now mapped to Bank A. Slot 0
  stays at `0x20000`, so it now points to the former Bank A. Download the Lua ROM image
  again after the swap.
- An upload from slot 0 retrieves logs from backup RAM regardless of the image in Bank B.

[rom-image-format]: lua_embedded/internals_lua_rom.md#header-fields-and-target-abi

- Use `dfu-util -l` to list the slot.
  ```
  $ dfu-util -l
  dfu-util 0.9

  Copyright 2005-2009 Weston Schmidt, Harald Welte and OpenMoko Inc.
  Copyright 2010-2016 Tormod Volden and Stefan Schmidt
  This program is Free Software and has ABSOLUTELY NO WARRANTY
  Please report bugs to http://sourceforge.net/p/dfu-util/tickets/

  Found DFU: [04d8:eed3] ver=0093, devnum=17, cfg=1, intf=2, path="3-4.2", alt=0, name="RIOT-OS Slot 0", serial="09HMMKAG040334"
  ```

## DFU Mode vs Normal Mode

- The `usb_thread` runs CDC + DFU (not DFU Runtime) + HID stacks concurrently, allowing `DFU_DNLOAD` and `DFU_UPLOAD` requests to be handled immediately without rebooting.
- Before erasing slot 0, the device disables matrix key handling and shuts down the Lua
  runtime. This applies to both image types because Lua can still reference the keymap
  stored there.
- The `usb_thread` keeps the DFU USB stack active at all times. During a `DFU_DNLOAD` operation, this state is referred to as dedicated DFU mode (or simply **DFU mode**), while the regular operating state is referred to as **normal mode**.
  - Example: calling `fw.dfu_mode()` transitions the device into dedicated DFU mode.
- At startup, the system determines whether to enter DFU mode (e.g., due to a hard fault) or normal mode (e.g., after a power-on or system reset).

## Manifestation Tolerance

- The DFU USB stack advertises being manifestation tolerant, so it does not automatically reboot after downloading.
- Use `dfu-util -R` to explicitly trigger a reboot if needed.

## DFU_UPLOAD

- `DFU_UPLOAD` is handled to capture backup RAM logs in both DFU mode and normal mode.

## DFU_DNLOAD Workflow

- The first `DFU_DNLOAD` Setup stage disables matrix key handling and requests DFU mode.
  Its Data stage buffers the complete first transfer (up to the advertised 512 bytes)
  without initializing the flash writer.
- `DFU_GETSTATUS` keeps the host in `DFU_DL_BUSY` until `main_thread` has left normal
  mode and destroyed the Lua state. Only then does it initialize the flash writer, erase
  the first block, and commit the buffered transfer. For a Lua ROM image, it first
  requires a complete 16-byte RIOT prefix and checks that the declared payload size
  (`start_addr`) fits in `SLOT0_LEN - RIOTBOOT_HDR_LEN`. A rejected prefix leaves flash
  untouched. Headerless firmware bypasses this size check.
- The first transfer of a Lua ROM image contains bytes from the 1 KiB header.
  Initializing the flash writer erases the entire first 8 KiB block, which also holds the
  first 7 KiB of payload space. Lua may still reference objects there, so both Lua ROM
  and headerless firmware downloads wait for Lua to shut down before erasing the block.
- Subsequent transfers are streamed to flash and transition to `DFU_DL_IDLE` when
  complete. Uploads and downloads use exclusive DFU states and share the same transfer
  buffer. Requests exceeding the advertised transfer size are rejected. Both download
  types check each chunk against `SLOT0_LEN - writer.offset` before writing, preventing
  a cumulative download from overflowing the flash (overlapping into SmartEEPROM). The
  writer offset includes the ROM signature skipped during streaming.
- `main_thread` handles Escape in DFU mode as a system reset. On a request for normal
  mode, it validates and binds the ROM pool through `luaR_bind()`. It enters normal mode only after successful binding and before creating a Lua state.
- The final `DFU_DNLOAD` request (`wLength = 0`) flushes the received bytes. For a Lua ROM
  download, the flash writer then writes the RIOT signature and the `usb_thread` signals
  the main thread to bind the image and return to normal mode. The host is responsible for
  sending the complete ROM image and allowing the main thread to process the signal before
  starting another download.
- When the host polls for completion, the `usb_thread` re-enables matrix key handling and
  reports `DFU_IDLE`. After a headerless firmware download, the main thread remains in DFU
  mode. The host can send `DFU_DETACH` to trigger BKSWRST, and Escape triggers a system reset.

## Logging

- The firmware can output logs in both DFU mode and normal mode.
- Logs can be captured by `dfu-util` at any time.

## Legacy Flashing via mdloader

- The monolithic firmware can also be flashed using the legacy `mdloader`.
- A large combined image is written, consisting of:
  - A small application at address `0x00000` that performs BKSWRST.
  - Padding filled with `0xFF` bytes to align the monolithic firmware at Bank B (`0x20000`).
  - The monolithic firmware itself.
