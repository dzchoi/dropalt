# Lua ROM images

`daluac` compiles the keymap into a **Lua ROM image**, called a **ROM image** in this
document. Device Firmware Upgrade (DFU) transfers the file to the keyboard's flash. The
Lua virtual machine reads bytecode and immutable objects directly from flash. Closures
and other mutable execution state live in RAM.

| Term | Meaning |
| --- | --- |
| **ROM image** | Complete keymap file, including its header and payload |
| **header** | The reserved `RIOTBOOT_HDR_LEN` bytes, currently 1 KiB, containing the header fields and zero padding |
| **header fields** | The 32-byte `luaR_Header` structure, comprising the 16-byte RIOT prefix and 16 bytes of Lua metadata |
| **payload** | Native Lua prototypes, arrays, strings, and hash buckets stored after the header |
| **REPL binary chunk** | Ordinary Lua-dumped bytecode sent by the read-evaluate-print loop (REPL). The keyboard reconstructs its prototypes in RAM. |
| **firmware image** | Headerless firmware file, also transferred through DFU |

A prototype (`Proto`) describes a compiled Lua function, including its bytecode,
constants, and nested prototypes. A closure combines a prototype with the captured
variables it needs at runtime.

## Ownership and invariants

| Storage | Objects and data | Lifetime |
| --- | --- | --- |
| ROM | `Proto` records, instructions, one `TValue` constant array per prototype, child-prototype pointer arrays, `Upvaldesc` descriptors, `LocVar` records, line information, and deduplicated `TString` objects | Image lifetime |
| ROM | Extended RIOT header and short-string hash buckets and chains | Image lifetime |
| RAM | Lua states, closures, shared `UpVal` cells, tables, stacks, userdata, RAM string table and cache | Owned and collected by the Lua state |
| RAM | Newly allocated strings; short strings equal to a ROM string reuse that ROM object instead | Owned and collected by the Lua state |

Every non-NULL reference from a ROM record stays within the payload. In particular, ROM
prototypes cannot retain RAM closures or mutable upvalue cells. `Upvaldesc` records
describe how closures capture variables; the corresponding `UpVal` cells are separate RAM
objects.

The bound image and its string pool outlive individual `lua_newstate()` / `lua_close()`
cycles. The application must bind the image before creating any Lua state and destroy all
Lua states before rebinding or replacing it. Flash must remain unchanged while a state
can reference it. The ROM API does not track live states or enforce this ordering.

## Source map

Device sources live in `dropalt`; host sources live in its sibling `dalua` repository.
The links below identify the implementation boundaries.

| Responsibility | Implementation |
| --- | --- |
| Shared image contract and device/host interfaces | [`lrom.h`](../riot/build/pkg/lua/lrom.h), also present in the host repository |
| Device ABI assertions, validation, binding, root-closure loading | [`lrom.c`](../riot/build/pkg/lua/lrom.c) |
| Persistent device-side package changes | [`0010-PATCH-Native-ROM-prototypes-and-string-pool.patch`](../riot/pkg/lua/patches/0010-PATCH-Native-ROM-prototypes-and-string-pool.patch) |
| Compilation and combination of input scripts | Host [`dacomp.c`](../../dalua/dacomp.c) |
| Target layout and record emission | Host [`lrom.c`](../../dalua/lrom.c) |
| CLI, image address, image version, output | Host [`daluac.c`](../../dalua/daluac.c) |
| State creation and slot binding | [`lua.cpp`](lua.cpp) |
| Private keymap environment and execution | [`lkeymap.cpp`](lkeymap.cpp) |
| Flash replacement ordering | [`usb_dfu.cpp`](../usb/usb_dfu.cpp); broader flow in [Monolithic Firmware](../internals_monolithic_fw.md#dfu_dnload-workflow) |

`riot/build/pkg/lua` is generated package source. Device changes must also be represented
in the RIOT package patch to survive package preparation.

The repositories share `lrom.h`. Device `lrom.c` implements `luaR_bind()` and
`luaR_load()`. Host `lrom.c` implements `luaR_dump()` using Lua's `lua_Writer` callback.

## Header fields and target ABI

The native object layouts and absolute addresses tie the image to the firmware's
application binary interface (ABI) and flash layout. The Lua metadata uses the RIOT
header's reserved padding. The first 16 bytes keep the RIOT field layout and checksum
coverage. Bytes 32 through 1023 are zero with the current layout.

The default complete-image base in `daluac` is `SLOT0_OFFSET = 0x20000`. The header
starts there, and the exporter derives the payload base:

```text
payload_base = image_base + RIOTBOOT_HDR_LEN = 0x20000 + 0x400 = 0x20400
```

The shared `lrom.h` supplies defaults for both constants. Device builds use RIOT's
definitions; the guarded defaults apply to the host unless overridden at build time.
`RIOTBOOT_HDR_LEN` also controls the emitted header length, keeping address calculation
and header emission consistent. Keep the host defaults aligned with the device's board
configuration. `--image-base <address>` before the script filenames overrides the
complete-image base for another target layout. The address must be four-byte aligned, and
the complete image must fit in the 32-bit device address space.

All non-NULL image pointers are absolute 32-bit device addresses, calculated as
`payload_base + payload_offset`. The device performs no relocation. Empty arrays have
zero counts and NULL pointers; allocated records and arrays start at four-byte-aligned
addresses.

The extended RIOT header begins at the **ROM image base**, before the payload. Each
header field is a little-endian `uint32_t`; offsets below are relative to the ROM image
base. The root prototype begins directly at the payload base.

| Offset | Field | Meaning |
| --- | --- | --- |
| 0 | `magic_number` | Existing RIOT magic, `0x544f4952` (bytes `52 49 4f 54`) |
| 4 | `version` | Partition version from the latest script modification time. |
| 8 | `start_addr` | Payload size, excluding the reserved header |
| 12 | `chksum` | RIOT prefix checksum; also the string hash seed |
| 16 | `abi` | `LUA_ROM_ABI`, currently `0x00050304` |
| 20 | `root` | Root `Proto` address; also the required payload base |
| 24, 28 | `buckets`, `nbuckets` | Address and count of the short-string hash buckets |

The exporter keeps its own object lists for layout and deduplication, but does not
serialize validation directories. Child-prototype pointer arrays remain ordinary
`Proto.p` dependencies used by Lua itself.

The target uses little-endian Lua 5.3 records with these sizes:

| Type | Bytes |
| --- | --- |
| Pointer, `size_t`, `lua_Integer`, `lua_Number`, `Instruction` | 4 each |
| `TValue` | 8 |
| `TString`, `UTString` | 16 each |
| `Proto` | 80 |
| `Upvaldesc` | 8 |
| `LocVar` | 12 |

`lua_Integer` is a 32-bit integer and `lua_Number` is a 32-bit float. Native headers
retain their unused fields and padding. `TString` bytes begin after `sizeof(UTString)`
and include a terminating NUL in addition to their stored length; embedded NUL bytes are
valid string content.

The exporter places fields at target offsets. Only the fixed-width header and the
instruction and line-number arrays have the same memory layout on both builds and can be
copied directly. Device-side assertions check field offsets, sizes, tags, and the
short-string threshold.

## Host export

Compilation produces one root prototype. With multiple input scripts, a wrapper executes
each script in order with a shared `_ENV` and passes each script's results to the next.
The host calls `luaR_dump(L, image_base, version, writer, data)` with that Lua closure on
top of the stack. `image_base` addresses the header, and the payload begins
`RIOTBOOT_HDR_LEN` bytes later. The exporter leaves the stack unchanged and owns the
image buffer. After successful emission, it passes the complete header and payload to the
writer, then frees the buffer. A writer must copy or consume those bytes during its call;
it returns zero on success or a nonzero value to abort. `luaR_dump()` propagates that
nonzero result, or returns `LUA_ERRMEM` for allocation/size failure and `LUA_ERRRUN` for
an invalid base, closure, or unsupported constant. The CLI's writer handles stdout errors
and partial writes.

The exporter works in two logical passes:

1. Collect prototypes in parent-first order and collect strings by length and byte
   content. Deduplication covers constants, source names, local names, and upvalue names
   across the entire image. Assign payload offsets to all prototype records, each
   prototype's arrays, string records, and hash buckets. The root prototype occupies
   offset zero. Counts and target widths determine the final payload size; metadata
   occupies the reserved RIOT header.
2. Finalize the RIOT header and checksum, then emit native records and absolute pointers.
   Compute string hashes with that checksum. Zero-filled output supplies unused header
   fields, padding, NULL caches, and string terminators.

The exporter emits at least one short-string bucket. Bucket count is the smallest power
of two at least as large as the number of ROM short strings. Strings are emitted in
increasing address order and prepended to their bucket chains, so `u.hnext` links descend
strictly by address.

The RIOT Fletcher-32 checksum covers bytes `[0, 12)`, including payload size. It seeds
string hashes, so layout precedes its calculation. It does not cover Lua metadata,
reserved padding, or the payload. Fletcher-32 receives a count of six 16-bit words. The
exporter and device reuse the existing checksum implementation and require little-endian
execution.

Identical compilation inputs, addresses, and version metadata produce identical images;
changing input timestamps can change the seed and hashes.

## Device initialization and loading

1. Boot-mode selection calls `global_lua_state::bind_rom_image()` on slot 0 before
   selecting normal mode. Leaving DFU mode uses the same binding call; an invalid image
   keeps the device in DFU mode. Both calls require no live Lua states.
2. `luaR_bind(header, capacity)` validates the bootstrap metadata and RIOT prefix
   checksum, then publishes `luaR_header`, a RAM pointer to the header fields in flash. A
   failed binding leaves the previous pointer unchanged. The second argument is the
   readable payload capacity, not an unvalidated size read from the image. Each
   activation validates once.
3. `global_lua_state::init()` creates the RAM state and loads the keymap using the bound
   image. It does not bind or validate again. `lua_newstate()` selects the bound header's
   `chksum` as the seed before `luaS_init()` and `luaT_init()` create startup strings.
   Core Lua retains its usual random-seed behavior when no image is bound; the
   application requires an image.
4. `luaR_load()` uses a protected call to create and anchor a fresh RAM root closure,
   attach the ROM root, and allocate fresh upvalue cells. If present, its first upvalue
   receives the global environment. The API leaves either the closure or an error on the
   stack and returns a Lua status.
5. `load_keymap()` replaces the root's first upvalue with the module's private
   environment, whose metatable resolves missing names through `_G`. It executes the root
   with `"keymap"`, retains the returned handlers in the registry, and collects
   unreachable RAM objects.

Binding the ROM pool after state creation would allow equal RAM and ROM short strings to
coexist with different pointers, breaking equality and table lookups. This ordering also
applies to metamethod names such as `"__index"` and the fixed memory-error message.

Closing the state frees only state-owned allocations. It leaves `luaR_header` and all ROM
records intact for subsequent state creation.

## String interning and hashing

Short strings have `length <= LUAI_MAXSHORTLEN` (currently 40). Lua relies on their
canonical pointer identity for equality and table keys. `internshrstr()` computes the
state-seeded hash, searches the ROM bucket and immutable `u.hnext` chain first, then
searches or extends the ordinary RAM intern table. Its bucket index is
`hash & (nbuckets - 1)`.

ROM entries never join `global_State.strt`: resizing that RAM table rewrites chain links.
The RAM string cache and hash table remain state-owned. An ordinary binary REPL chunk
reaches the same constructors through `LoadString()`, so its short strings also reuse ROM
objects.

Long strings are compared by content and require no canonical interning. A
runtime-created long string remains in RAM even when equal content exists in the ROM
pool. Both copies must hash equally for table-key lookup, so RAM and ROM use the same
image seed and `luaS_hash()` algorithm. Every ROM string has a precomputed hash.
`TString.extra` has different meanings for the two kinds:

* Long strings use `extra = 1`, preventing lazy hashing from writing flash.
* Short strings use zero for ordinary strings or the reserved-word index for Lua
  keywords. The exporter supplies keyword tags; parser initialization, when built, does
  not overwrite ROM tags. The keyboard normally excludes the source parser.

## Garbage collection and closures

The garbage collector (GC) does not own ROM objects. ROM strings and prototypes have
`ROMBIT` (bit 4) and `BLACKBIT` (bit 2) set, producing `marked = 0x14`, with both white
bits clear. They never enter allocation, gray, fixed, or sweep lists. Ordinary marking
therefore skips them. They are neither freed at state destruction nor counted as Lua heap
allocations.

Permanent blackness is valid because the ROM graph has no RAM dependencies to trace.
Emitted `next` fields are NULL; prototypes also have NULL `gclist` and `cache` fields.
`luaC_fix()` returns immediately for ROM objects, avoiding the header writes and list
insertion used for state-owned fixed strings.

`pushclosure()` caches only on non-black prototypes. Permanently black ROM prototypes
consequently keep a NULL cache, while RAM prototypes retain existing cache behavior. ROM
functions can allocate additional closures where cache reuse would otherwise apply.
Nested closure creation still uses `luaF_findupval()`, parent upvalue references, and the
existing reference counts; captured mutable variables remain shared through RAM `UpVal`
cells.

## Validation and flash replacement

The caller supplies a `const luaR_Header *` addressing a readable `RIOTBOOT_HDR_LEN`-byte
header followed by `capacity` readable payload bytes. The reserved header length is fixed
by the build configuration; its fit and alignment are checked at compile time. The
application supplies the fixed slot 0 header address. `luaR_bind(header, capacity)`
checks 32-bit address bounds and alignment, the RIOT magic, Lua ABI, a payload size that
fits the slot, and a root address equal to the payload base. It also checks that the
bucket array lies after the root and within the payload, with a power-of-two count. It
then checks the standard RIOT prefix checksum over the first 12 bytes. Only success
publishes the header pointer. Binding neither scans the payload nor follows pointers from
the object graph.

Graph correctness belongs to the matching host exporter and Lua compiler. The device does
not walk prototypes or strings, check constant tags or upvalue indices, or verify
instructions. Lua metadata and payload corruption are not covered by a checksum. No Lua
state may use the descriptor before bootstrap validation succeeds.

DFU replacement must preserve the image until the last referencing state has been
destroyed. The first transfer is at most 512 bytes, all within a ROM image's 1 KiB
header. Initializing the flash writer erases the entire first **8 KiB block**, including
up to 7 KiB of ROM payload that Lua may still reference.

The first download transfer is buffered without initializing the writer. `DFU_GETSTATUS`
waits for normal mode to exit and destroy Lua before processing it. A RIOT-prefixed ROM
download must provide the complete 16-byte prefix in that transfer and declare
`start_addr <= SLOT0_LEN - RIOTBOOT_HDR_LEN`. Oversize or short prefixes are rejected
before the first erase. Headerless firmware does not use this declared-size check. Both
download types enforce the cumulative slot limit before passing each chunk to the flash
writer: `size` must fit in `SLOT0_LEN - writer.offset`. This offset counts all received
bytes, including the skipped RIOT signature in ROM downloads.
For an accepted first transfer, the writer erases the first flash block and commits the
buffered data. Later transfers stream to flash. At the end of a ROM download, DFU flushes
the received bytes and writes the RIOT signature. The host is responsible for sending the
complete ROM image. A short download can leave an incomplete image with a valid RIOT
signature. Upload and download states are exclusive and share a 512-byte buffer.

After writing the RIOT signature, DFU signals the main thread to leave DFU mode. The main
thread binds the downloaded image before returning to normal mode. On the next
`DFU_GETSTATUS` poll, DFU re-enables matrix key handling and reports `DFU_IDLE`. The host
must allow the main thread to process the signal before starting another download because
the status response can arrive before the mode transition finishes.

## Decisions

* Share one `lrom.h` for the image contract and both module interfaces, while each
  repository's `lrom.c` implements only its side. Use Lua's `lua_Writer` callback for
  host output so the shared API does not depend on host compiler buffer types. Keep
  guarded board defaults in the same header and let RIOT supply device values. Define
  `image_base` as the header address and derive the payload base internally, keeping the
  CLI and API consistent with the complete-image terminology.
* Follow Lua's type naming (`lua_State`, `luaL_Buffer`) with `luaR_Header` for the
  32-byte header fields. `luaR_header` holds the persistent binding established by
  `luaR_bind()`. The reserved header is still 1 KiB, including zero padding. Keep
  validation inside `luaR_bind()` and bind at entry to normal mode, once per activation.
  State creation reuses the persistent binding.
* Extend the standard RIOT prefix within its reserved area to keep one header and one
  magic number. Reuse `start_addr` for payload size and `chksum` for the hash seed. Keep
  the first 16 bytes and checksum coverage compatible with RIOT tools; the Lua ABI
  identifies the metadata format. The root address also identifies the expected payload
  base, avoiding a second address field.
* Trust the matching exporter for graph correctness and keep only the RIOT prefix
  checksum. This keeps device validation compact and avoids a payload scan, per-object
  runtime verification, and serialized object directories. Host tests independently
  traverse the emitted graph; the device checks bootstrap bounds, format compatibility,
  and the prefix checksum before use.
* Preserve native object layouts and unused fields to keep VM accessors, debug metadata
  access, and RAM prototypes compatible. A ROM prototype and all its arrays share image
  ownership; ordinary loaded prototype arrays remain state-owned, so arrays need no
  separate ownership flags.
* Use `UINT32_MAX` as the exporter's internal absent-offset sentinel. Offset zero is a
  valid payload address for the root; only absent references emit NULL.
* Resolve absolute pointers on the host to avoid device relocation, RAM copies, or a
  second family of object accessors. The trade-off is fixed-address, ABI-specific images
  that must be recompiled when the contract changes.
* Deduplicate all string roles in one pool and use separate immutable ROM hash chains.
  This preserves short-string identity without modifying the resizable RAM intern table
  or adding per-string RAM bookkeeping.
* Use the finalized RIOT header checksum as the shared hash seed. This permits
  precomputed hashes with consistent long-string table lookup and replaces per-state hash
  randomization with an image-defined seed.
* Exclude the immutable graph from GC through permanent blackness and disable its
  prototype cache. A RAM side cache would require additional weak-reference and
  collection bookkeeping; the existing RAM cache and upvalue model suffice.
* Version the native ABI independently of REPL binary chunks. ROM images and REPL chunks
  have distinct loading paths; REPL chunks retain their format and can still share
  canonical ROM short strings.

## Development and verification

When changing native layouts, tags, numeric representation, short-string limits, or
hashing, update the target assertions, host emission schema, both copies of `lrom.h`, and
`LUA_ROM_ABI` together. Regenerate the device package patch and recompile keymaps.
Changing only the payload address also requires re-export; ordinary serialized keymap
chunks cannot serve as ROM images.

From `user_logic/`, generate a ROM image with:

```sh
daluac class.lua effect.lua lamp.lua keymap.lua export.lua > bytecode.bin
```

From the dropalt repository root, use these checks:

```sh
make
python3 lua_embedded/tests/lua_rom/check_image.py ../dalua/.build/daluac
lua_embedded/tests/lua_rom/run_runtime.sh
lua_embedded/tests/lua_rom/run_dump.sh
python3 lua_embedded/tests/lua_rom/check_dfu.py
python3 lua_embedded/tests/lua_rom/check_mode_entry.py
```

* The firmware build checks the actual target ABI with the ARM compiler.
* `check_image.py` independently inspects exported target layouts, absolute pointers, the
  compact header, RIOT prefix checksum, remaining zero padding, deduplication, hashes,
  metadata seed, deterministic output, default and explicit base addresses, CLI rejection
  cases, multi-script composition, and both project keymaps' slot fit. It traverses
  prototype and string references without relying on object directories.
* `run_runtime.sh` uses native host fixtures in read-only memory on Linux x86-64. It
  checks startup interning, binary-chunk loading, long-string keys, shared upvalues, RAM
  closure caching, GC, and state recreation. Only this fixture build disables target ABI
  assertions; it does not execute the exported ARM-layout image on a device. It also
  checks bootstrap bounds and format rejection, the prefix checksum, and the boundary
  between validation and exporter-owned object graph correctness.
* `run_dump.sh` checks the host interface's writer output, nonzero result propagation,
  stack preservation, retry after writer failure, and rejected inputs.
* `check_dfu.py` exercises the actual download/status handlers with mocked flash and USB
  operations, checking first-erase ordering for both ROM and firmware images, rejection
  of oversize ROM declarations and short prefixes before erasure, slot bounds, and mode
  signals at download start and completion. It also checks finalization when the received
  ROM length differs from the declared length. Hardware validation is separate from these
  host checks.
* `check_mode_entry.py` exercises production boot selection and DFU exit with mocked
  image binding. It checks one bind per activation, forced-DFU gating, and rejection of
  invalid images before returning to normal mode.
