# Release notes - pcie.library 3.0

Changes since v2.8, when the library was called `bcmpcie.library`.

---

## Breaking changes

- **The library is now `pcie.library`, and each kind of Pi has a module of its own beside it:**
  `bcm2711-pcie.hostbridge` for the Pi 4, Pi 400 and CM4, `bcm2712-pcie.hostbridge` for the
  Pi 5. All go to `LIBS:`; the library loads the module that fits the machine.
- **`bcmpcie.library` stays, as a forwarder to `pcie.library`,** so drivers built for 2.x keep
  working. The emu68-driver-stack Installer puts it in place of the 2.x one.
- **Remove every 2.x `bcmpcie.library`, or replace it with the forwarder.** A 2.x one sets the
  PCIe port up a second time the moment any old program opens it (an `lspci` from 2.x is enough),
  and every device behind the port stops working until the next reset. If the system was booted
  from an NVMe drive, that takes the system disk away.
- **A custom Kickstart needs `pcie.library` and the Pi's module** (`bcm2711-pcie.hostbridge` on a
  CM4 or Pi 4) in place of `bcmpcie.library`. The forwarder is not needed in the ROM when the
  drivers in it are 3.0 ones. **Update the disk before the first boot with such a Kickstart:**
  with no `bcmpcie.library` in the ROM, AmigaOS loads the one in `LIBS:` when an old program asks
  for it, so a 2.x file left there does the damage described above. Replace `LIBS:bcmpcie.library`,
  `LIBS:openpci.library` and `C:lspci` with the 3.0 files.

---

## New features

- **Raspberry Pi 5: the external PCIe connector.** It needs an Emu68 for the Pi 5 with
  `devicetree.resource` 2.0 that describes the port in its device tree; the Pi 5 betas up to
  0.2.7 do not, and the port stays off there. The port the Pi's own I/O chip (RP1) uses is left alone. With nothing
  connected the library still opens and `lspci` shows the port alone.
- **Raspberry Pi 5: each message interrupt of a device on the connector can be a line of its
  own,** through the Pi's MIP, in place of one line shared by all of them. It needs
  `interrupt.library` 2.1 with `LIBS:bcm2712-mip.intc` and an Emu68 whose device tree gives the
  port a window to the MIP. Without them everything works as before. A device gets at most 8
  messages this way. `lspci` shows which one is in use.

---

## Fixes

Against the `bcmpcie.library` 2.6 that came with the Pi 5 beta of Emu68:

- **An NVMe drive on the Pi 5 is found after every power-on.** The drive's transfers went to the
  wrong place in memory unless the Pi's bootloader had left a particular setting behind, and
  `nvme.device` then found no drive.
- **An NVMe drive on the Pi 5 is found without NVMe in the bootloader's boot order.** Some drives
  (a WD SN520 here) stop answering when they wait too long after power-on, which is the case by
  the time AmigaOS starts. When the port finds nothing, the library now switches the connector's
  power off and on and tries once more.
- **The Pi 5's PCIe port is reset and set up from scratch** when the library starts, as Linux
  does it, where it used to run on what the bootloader left.

On all machines:

- **`lspci` shows the name of the driver that uses a device** (`nvme.device`, `xhci.device`).
  For an NVMe drive it could print random characters. This needs the 3.0 `lspci` and the drivers
  of this release.
- **The library starts about 0.2 s sooner on a Pi 5.**
- **Closing the library for the last time frees all its memory.** A little was lost each time,
  for example each time `lspci` ran with no driver loaded.
- **A card with a memory area too large for the Pi's PCIe window no longer loses its other areas.**
  An area of 4 GiB or more, as large graphics cards have, could take the place of the card's next one.
- **Without `gic400.library` the bus still comes up on a Pi 4 or CM4,** with no interrupts for
  its devices; the library used to refuse to open. `nvme.device` 1.11 works that way, slowly.
- **Two devices behind a PCIe switch can share an interrupt pin** (INTx) on an Emu68 that carries
  `interrupt.library`: both get their interrupt. On every other Emu68 the second one is still
  refused with `PCIE_ERR_BUSY`. Devices that use MSI or MSI-X, as all drivers of the
  emu68-driver-stack do, never shared a line.
- **A driver on an interrupt pin must say truthfully whether an interrupt was its device's**
  (developer guide, "Writing an INTx server for a shared line"). On an Emu68 with
  `interrupt.library`, a pin whose interrupts nobody claims is switched off after 1000 of them
  within a second.

---

## For developers

- **Names.** Open `pcie.library` version 3 and include `proto/pcie.h`; the library base macro is
  `PCIE_BASE_NAME`. `proto/bcmpcie.h` is gone. `<libraries/bcmpcie.h>` and
  `<libraries/bcmpcie_errors.h>` remain and include `<libraries/pcie.h>` and
  `<libraries/pcie_errors.h>`. LVOs and behaviour of every call are as in 2.8.
- **`pci_bus()` returns `EmuPCIeBus`** (`<libraries/pcie.h>`) while a bus is up. It has the value
  of `BCM2711PCIeBus`, which stays defined, so an existing test passes on a Pi 5 too. After a
  successful `OpenLibrary("pcie.library", 3)` there is no need to test it.
- **`find_package(Emu68PCIe 3.0)`**: a request for 2.x no longer matches.
- **Host-bridge modules.** Support for a PCIe host bridge is a library named after the bridge's
  device-tree `compatible` string, with the seven calls of `sfd/pcihostbridge.sfd`
  (`<libraries/pcihostbridge.h>`). See the developer guide, §16.
- **New tag `PRM_DMAOffset`** for `GetBoardAttrsA()` (`<libraries/pcie.h>`): what to add to a 68k
  address of RAM to get the address a device uses for it. The answer has 64 bits. It is 0 on every
  Pi so far. Preset the variable to 0, which a library without the tag leaves alone. See the
  developer guide, §10.
- **New tag `PRM_DMAWindow`:** the bounds of the RAM a device reaches. Today
  that is all the RAM the Pi gives AmigaOS. A driver that asks keeps working if a later Emu68 makes
  the window smaller. The library's own DMA memory calls keep to the same window.
- **New tag `PRM_MessageController`:** the name of the hardware that receives a device's MSI and
  MSI-X messages, for display.
- **`struct PCIHostBridge` has two more fields,** `hb_MsgBlock` and `hb_MsgWindow`: an interrupt
  controller outside the bridge that can receive messages, and the PCI addresses the bridge
  forwards to it. The library refuses a module built without them, so install the library and the
  modules together.
- **Host-bridge modules and the library can be updated separately from now on.** The library takes a
  module built with an older `struct PCIHostBridge` and reads 0 for the fields it lacks. It refuses
  one that sets a flag in the new field `hb_Flags` that it does not know. See the developer guide, §16.
- **`hb_FirstBus` is the number of the bridge's root bus,** and `HBMapConfig()` gets the bridge's own
  bus numbers. Nothing changes for a bridge whose root bus is 0, as on every Pi.
- **A host-bridge module can ask to keep the firmware's setup** (`PCIHBF_KEEP_SETUP`): bus numbers,
  bridge windows and BARs stay as they are. It is for machines whose firmware sets up PCI, and no Pi
  uses it. The device tree can state the BAR sizes of a device that must not be written to. See the
  developer guide, §16.
- **The library works with 64-bit PCI addresses inside.** A host-bridge module may report a window
  above 4 GiB. BARs are still placed below, so nothing changes on a Pi. `pci_logic_to_physic_addr()`
  returns NULL for an address above 4 GiB, in a BAR as in RAM.
- **`PRM_PCIToHostOffset` has openpci's meaning now:** what to add to a PCI address in the memory
  window to get its 68k address, `0x3a000000` on a CM4. It was always 0, which was wrong for that
  use. A program that took it for the offset of DMA addresses has to use `PRM_DMAOffset`; none of
  the emu68-driver-stack's drivers read it.
- **A bridge whose device-tree `status` is `reserved` is skipped,** as a disabled one is, with
  everything below it.
- **The bridge of a Pi 4 or CM4 follows the device tree** on an Emu68 whose tree has the
  `guest-ranges` flag. On every other Emu68 it is set up as before.
- `openpci.library` is 45.14: it forwards to `pcie.library`. Its calls are unchanged.

---

## Build & tooling

- `tests/run.sh host` runs the library's and the modules' sources on the PC, on device trees
  (`tests/README.md`).
- The library no longer uses `gic400.library` or `mailbox.resource`; the modules do.
- The modules take their interrupts from `interrupt.library` where Emu68 carries it, and from
  `gic400.library` otherwise. Building them, and the library, needs the headers of
  emu68-interrupt-library 2.1.
- `PCIE_MEM_WIN0_LO/HI(win)` step by 8 bytes per window, as the registers do. Only window 0 was
  ever used, so nothing changed on hardware.

---

# Release notes - bcmpcie.library 2.8

Changes since v2.7.

---

## Improvements

- **PCIe errors left from an earlier start are cleared when the library starts.** A device
  keeps its error record through a reboot, and while it holds an error, a new one of the same
  kind goes unrecorded. Builds with debug output, such as the stack's `-serial` archives, print
  the old errors once on the serial port, with the packet that failed.

---

## For developers

- `libraries/pci_constants.h` adds `PCI_ERR_UNCOR_STATUS`, `PCI_ERR_COR_STATUS` and
  `PCI_ERR_HEADER_LOG`, the offsets of the AER status and header log registers.

---

# Release notes - bcmpcie.library 2.7

Changes since v2.6.

Nothing changes for users: the library finds the PCIe bus and its devices as 2.6
did.

---

## Build & tooling

- The controller's device-tree cells (its MMIO window, the interrupt map and
  its phandles) are read with emu68-common's `be32()`, as device-tree cells are
  big-endian. On m68k the code is the same as before.
- `find_package()` asks for emu68-common 2.5, the first with `be32()`.

---

# Release notes - bcmpcie.library 2.6

Changes since v2.5.

---

## Breaking changes

None.

---

## Build & tooling

- The SFD headers come from emu68-common's `emu68_sfd_headers()`; the
  library's own `GenerateSfdHeaders.cmake` is gone.
- `find_package()` names the oldest version of each dependency the library
  builds against: emu68-common 2.1 (for `emu68_sfd_headers()`),
  gic400.library 1.3. An older one now fails at configure instead of
  mid-build.
- The `mailbox.resource` client headers come with the toolchain image
  (amiga-build-container); the library no longer finds a `mailbox` CMake
  package.

---

## For developers

- The interrupt-type flags `PCI_IRQ_INTX`, `PCI_IRQ_MSI`, `PCI_IRQ_MSIX` and
  `PCI_IRQ_ALL_TYPES` move to a new public header, `<libraries/bcmpcie.h>`,
  which `proto/bcmpcie.h` includes: a driver no longer needs
  `pci_constants.h` for `AllocIntVectors()`. `pci_constants.h` includes the
  new header, so existing code builds unchanged.

---

# Release notes — bcmpcie.library 2.5

Changes since v2.4.
---

## Breaking changes

None.

---

## Improvements

- **Cheaper interrupts.** MSI and MSI-X interrupts are now masked inside the
  Pi's PCIe controller instead of at the device. `xhci.device` and
  `nvme.device` use this to spend less time on every interrupt.

---

## Fixes

- **PCIe devices now work on a CM4 with 4 GB of RAM or more.** No device could
  transfer data there, so an NVMe drive, for example, never came up.
- **A removed INTx interrupt server could leave its device interrupting.**
  Masking an INTx interrupt had no effect.
- **A stray MSI message no longer raises an interrupt nobody handles.**
  Messages are delivered only for vectors that have a server attached.
- **A possible crash at boot** if memory ran out while scanning the PCIe bus.

---

## For developers

- **`MaskIntVector` / `UnmaskIntVector` on MSI and MSI-X** gate the vector at
  the root complex: a local register write, cheap enough for every interrupt.
  Mask in the interrupt server, unmask once the task has drained; a message
  that arrives in between fires on unmask. Both always return `TRUE`.
- **On INTx** they write the INTx-disable bit of the PCI command register and
  return `TRUE`; the old "deferred" `FALSE` result is gone.
- **INTx lines can be shared.** An INTx interrupt server must test a
  memory-mapped register of its own device and return "not handled" (Z flag
  set) unless that device raised the interrupt. Until `gic400.library` chains
  servers, a second server on a line gets `PCIE_ERR_BUSY`. See the developer
  guide, §9.
- **One server per vector.** `AddIntVectorServer` on a vector that already has
  one returns `PCIE_ERR_BUSY` instead of replacing it, and `RemIntVectorServer`
  ignores a server that is not the vector's. `FreeIntVectors` detaches a server
  that is still attached.
- **A device whose INTx pin is not in the interrupt map gets no INTx**
  (`AllocIntVectors` with only `PCI_IRQ_INTX` returns `PCIE_ERR_NODEV`). It
  used to be registered on the wrong interrupt.
- **A device whose MSI-X table cannot be reached** is treated as having no
  MSI-X and gets MSI or INTx.
- The obsolete `pci_add_intserver` works on a device that has MSI but no INTx
  pin (after `EnableMSI`).
- Interrupt servers may use `A5` freely, as Exec allows.

---

# Release notes — bcmpcie.library 2.4

Changes since v2.3.

---

## Breaking changes

None.

---

## New features

### Can be built into a custom Kickstart ROM

`bcmpcie.library` now initialises early enough in the Kickstart boot sequence to
serve `xhci.device` and `nvme.device` before DOS exists. That is what makes a
ROM image that boots from a USB or NVMe drive possible.

Nothing changes for the normal `LIBS:bcmpcie.library` installation.

---

## Build & tooling

- Hardcoded `-m68040` removed — it overrode the toolchain's `M68K_CPU`, so
  non-68040 builds produced 68040 code.

---

# Release notes — bcmpcie.library 2.3

Changes since v2.2.

---

## Breaking changes

None.

---

## Improvements / Maintenance

### New shared PCIe interrupt-vector helper

A new public header, `include/libraries/pci_irq.h`, wraps the typed
multi-vector interrupt API introduced in 2.0 into two inline calls:
`pci_irq_attach()` (`AllocIntVectors` → `GetIntVectorType` →
`AddIntVectorServer`, unwinding cleanly if the server add fails) and
`pci_irq_detach()` (`RemIntVectorServer` + `FreeIntVectors`). It's unrelated
to the existing internal `pcie/src/pci_irq.c` (the MSI/MSI-X allocation core
this API is built on) — this is a small caller-side convenience header, not
a change to that engine. No change to the underlying API or its
MSI-X → MSI → INTx behavior — existing callers using the raw LVOs directly
are unaffected.

### `brcm_pcie_wait_mdio_value` uses the shared `mmio_poll_timeout` helper

The BCM2711 MDIO register wait loop now calls `emu68-common`'s shared
`mmio_poll_timeout()` instead of a hand-rolled poll loop. Same timeout
semantics. No functional change.

### GCC 16.1 build portability

`bcmpcie.library` and `openpci.library` now build cleanly under GCC 16.1. No
behavior change:

- `-ffreestanding` moved from link options to compile options, where it
  actually affects code generation — as a link-only flag it was silently
  inert.

### Dependencies

Building `bcmpcie.library` now requires **`emu68-common` 1.9.0** or later
(`mmio_poll_timeout()`, `include/iomem.h`).

---

# Release notes — bcmpcie.library 2.2

Changes since v2.1.

---

## Breaking changes

None.

---

## Improvements / Maintenance

### Debug output follows emu68-common's tier ladder

Verbose logging now gates on `TRACE` instead of the old `DEBUG_HIGH`, and logs
through `KprintfT` instead of `KprintfH`, matching emu68-common's cumulative
`PROFILE`/`DEBUG`/`TRACE` tier system. The build calls `emu68_debug_definitions()`
(renamed from `emu68_debug_backend_definitions()`) in `bcmpcie.library` and
`lspci`. No behavior change for consumers — the `EMU68_DEBUG_BACKEND` selection
(`pistorm` | `serial` | `off`) still works the same way.

### Fixed a garbled address in a trace log

`pci_bus_to_virt()`'s trace print shifted the 32-bit `pci_addr_t bus_addr` right
by 32 before widening it, always printing zero for the high half. It now widens
to `u64` before the shift. `TRACE`-only, no functional effect.

---

# Release notes — bcmpcie.library 2.1

Changes since v2.0.

---

## Breaking changes

None.

---

## Bug fixes

### No longer crashes on non-Emu68 systems

Opening the library on an Amiga without PiStorm/Emu68 used to crash the machine.
It now fails cleanly instead: `OpenLibrary` returns `NULL`, so software that needs
PCIe can handle its absence gracefully.


# Release notes — bcmpcie.library 2.0

Changes since v1.1.

---

## Highlights

A new **typed, multi-vector interrupt-allocation API**, and full **MSI-X**
support.  Drivers now choose the interrupt type explicitly and can request more
than one vector (multi-vector MSI-X and multi-message MSI).

---

## Breaking changes

None to the ABI.  All v1.x functions keep their LVOs and behaviour; the new
functions are appended (LVOs -342 … -378), so drivers built against 1.x —
including `xhci.device` — continue to work without recompilation.

The previously *transparent* MSI-X behaviour (where `EnableMSI` could silently
pick MSI-X) has been removed: the obsolete calls are now strictly single-vector
**MSI or INTx, never MSI-X**.  MSI-X is reached only through the new API.

---

## New features

### Typed, multi-vector interrupt API

| LVO | Function | Purpose |
|-----|----------|---------|
| -342 | `LONG AllocIntVectors(dev, min, max, flags)` | Reserve `[min,max]` vectors of the best allowed type (MSI-X → MSI → INTx); returns the count (≥ `min`), or a negative `PCIE_ERR_*` |
| -348 | `void FreeIntVectors(dev)` | Release the allocation |
| -354 | `LONG AddIntVectorServer(dev, vec, isr)` | Install a server on vector `vec` (and unmask it); `PCIE_OK` or a negative `PCIE_ERR_*` |
| -360 | `void RemIntVectorServer(dev, vec, isr)` | Remove a vector's server |
| -366 | `BOOL MaskIntVector(dev, vec)` | ISR-safe per-vector mask; returns whether the mask took effect |
| -372 | `BOOL UnmaskIntVector(dev, vec)` | ISR-safe per-vector unmask; returns whether the unmask took effect |
| -378 | `ULONG GetIntVectorType(dev)` | Active type: `PCI_IRQ_MSIX/_MSI/_INTX` (0 if none) |

`flags` is a mask of `PCI_IRQ_INTX | PCI_IRQ_MSI | PCI_IRQ_MSIX`
(`PCI_IRQ_ALL_TYPES`) from `<libraries/pci_constants.h>`.  A type is attempted
only when its bit is set, so omitting a bit disables it — drop `PCI_IRQ_MSIX` to
forbid MSI-X, or pass `PCI_IRQ_INTX` alone to force the legacy line.

`MaskIntVector` / `UnmaskIntVector` return `BOOL`: `TRUE` when the change took
effect.  For level-triggered — and possibly shared — INTx, `FALSE` means the
change was deferred because the pending state did not match the request (on
mask, nothing was pending, so it is not our line; on unmask, an interrupt is
still pending — drain and retry).  This is the same INTx pending-guard the
obsolete `CheckSetINTxMask` provided.  MSI-X per-vector masking is mandatory and
always returns `TRUE`; for MSI, `FALSE` means the device has no Per-Vector
Masking Capability and so cannot be masked at the device.

### Typed error codes

The `LONG`-returning calls — `AllocIntVectors`, `AddIntVectorServer`,
`EnableMSI` and `FLR` — now report a typed code from the new public header
`<libraries/bcmpcie_errors.h>`: `PCIE_OK` (0) on success, or a negative
`enum pcie_error` (`PCIE_ERR_INVAL`, `_BUSY`, `_NODEV`, `_NOTSUPP`, `_NOMEM`,
`_IO`).  `AllocIntVectors` returns the positive vector count instead of
`PCIE_OK`.  Every failure is negative, so existing `< 0` / `< 1` / `!= 0` caller
checks keep working unchanged.  A header-only `pcie_strerror()` is provided for
debug logging — no extra library entry point.

### MSI-X

MSI-X is fully supported on the BCM2711 root complex (which delivers it
identically to MSI — a write to the MSI doorbell, demuxed by the shared
aggregation interrupt).  This fixes drives whose single-message MSI is broken,
e.g. the Micron 2300, which now works via MSI-X.

### Multi-vector

`AllocIntVectors` can reserve several vectors: MSI-X uses any free demux slots
up to the device's table size; multi-message MSI uses a power-of-two,
2^k-aligned contiguous slot block with the Multiple-Message-Enable field set to
log2(n).

---

## Obsoletions

`EnableMSI` / `DisableMSI` / `pci_add_intserver` / `pci_rem_intserver` /
`MaskMSI` / `UnmaskMSI` / `CheckSetINTxMask` are obsolete (still functional,
single-vector MSI/INTx, never MSI-X).  Use `AllocIntVectors` +
`AddIntVectorServer` / `RemIntVectorServer` and `MaskIntVector` /
`UnmaskIntVector` instead — the latter pair carries the same INTx pending-guard
status that `CheckSetINTxMask` returned.  `EnableMSI` and `FLR` now also report
the typed `PCIE_ERR_*` codes described above (their negative-on-failure contract
is unchanged).  See *Interrupts* in the developer guide for equivalences.

`emu68-nvme-driver` and `emu68-xhci-driver` have been migrated to the new API
and now use MSI-X when the device and controller support it.

---

## Implementation notes

The interrupt code was refactored around a shared `pci_irq` core that owns the
controller demux-slot pool and the per-device active allocation; the obsolete
calls are thin wrappers over it (locked to MSI/INTx).  No public `struct pci_dev`
change.

`gic400.library` ownership moved out of the library shim and into the controller
layer: it is now opened by `brcm_pcie_probe` (`brcm_pcie_open_gic400`) and the
`pcie.library` base no longer holds a `gic400Base`.  It is still required either
way — the BCM2711 MSI/MSI-X demux is delivered on a GIC aggregation interrupt
(a GIC SPI), and per-device INTx lines are GIC SPIs too — so this is a structural
change, not a dependency change.

---

## Build & tooling

* The embedded `$VER:` strings of `bcmpcie.library` and `openpci.library` are now
  stamped `MAJOR.MINOR` (the patch component is dropped), and `lspci` now carries
  a `$VER:` version stamp of its own.
* Stack-wide debug-backend selection: `-DEMU68_DEBUG_BACKEND=pistorm|serial|off`
  (via `emu68-common`).  `serial` routes debug to the AmigaOS serial console and
  is not ROM-able; `off` compiles debug out.
* Build adjustments for NDK 3.9 and `-O3`.
* A CI versioning / release-check workflow was added.


# Release notes — bcmpcie.library 1.1

Changes since v1.0.

---

## Breaking changes

None.  The library ABI, the public/openpci API, and the client-facing DMA
allocation contract are unchanged.  Drivers built against 1.0 — including
`xhci.device` — continue to work without recompilation.

---

## New features

### ROM-able library

`bcmpcie.library` is now built ROM-able and the build enforces it: an
`emu68_rom_check` step fails the build if any writable `.data`/`.bss` sneaks
into the image.  The library can therefore be placed in `LIBS:` or embedded in
a ROM image without modification.

---

## Bug fixes / Improvements

### Region-restricted DMA pools

The shared DMA pool that backs `AllocDMAMem` / `AllocateDMAMemoryForBoard` is
now built from a region-restricted allocator (`dma_mem`) that draws only from
Emu68 (Pi-DRAM) Fast RAM the PCIe DMA engine can actually reach.  Previously the
pool was an ordinary `CreatePool(MEMF_PUBLIC | MEMF_FAST, …)`, which could hand
back Fast RAM the inbound PCIe window does not decode (for example
Zorro/accelerator Fast RAM).  Every buffer served from the pool is now
guaranteed to be DMA-reachable regardless of which device uses it.

If no DMA-reachable region exists (for instance when the controller comes up
with no usable device tree), the library now refuses to initialise rather than
returning unreachable memory.

The system-memory region registered with the PCIe controller is likewise
restricted to the RAM covered by the inbound window (`dma-ranges`); Fast RAM
outside that window is skipped so that PCI-bus/physical address translation can
never resolve to memory the engine cannot reach.  When `dma-ranges` is
unavailable the previous behaviour (register all Fast RAM) is kept as a
fallback.

### Correct `dma-ranges` parsing and full memory-list walk

The device-tree `dma-ranges` parser now advances the cell cursor by a full
record per iteration and stops on a partial trailing record (`len >=
cells_per_record`), and only decodes the record at the requested index instead
of overwriting the output on every pass.  The system-memory walk iterates the
entire exec `MemList` (terminating on the list tail) under `Forbid()`/`Permit()`
instead of capping at a fixed bank count, and the Fast RAM region size is now
computed from the exclusive upper bound (`end - start`) rather than
`end - start + 1`.

### Millisecond-based delay helpers

All controller bring-up and reset timing now uses `delay_ms()` instead of
`delay_us(n * 1000)` — link-up polling and PERST# settling in
`brcm_pcie_probe`, the SSC settle in `brcm_pcie_set_ssc`, the 100 ms FLR wait in
`pci_flr`, and the post-firmware-reload settle in `pcie_hw_init`.  Timing
behaviour is unchanged; the call sites are simply clearer.

### VL805 firmware-reload command array refactor

The mailbox command buffer in `bcm2711_reload_vl805_firmware` is now populated
field-by-field into a plain local array rather than via an aggregate
initialiser.  This keeps the firmware-reload helper free of writable static
state, supporting the ROM-ability guarantee above.  No functional change to the
reload sequence.


# Release notes — bcmpcie.library 1.0

## What's Changed
* initial release as a standalone library by @rondoval in https://github.com/rondoval/emu68-pcie-library/pull/2
* See README.md for details

**Full Changelog**: https://github.com/rondoval/emu68-pcie-library/commits/v1.0
