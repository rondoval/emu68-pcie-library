# emu68-pcie-library

## Architecture Notes

**Three layers, each its own binary:**
- `pcie.library`: the generic PCI code and the public API (openpci v2 + v3 tag API + PCIe extensions). It knows no SoC. It opens `interrupt.library` only to receive message interrupts through a controller the module reports, and never `gic400.library` or `mailbox.resource`.
- `<name>.hostbridge`: one module per SoC's PCIe host bridge (`bcm2711-pcie`, `bcm2712-pcie`), an AmigaOS library with the seven calls of `sfd/pcihostbridge.sfd`. `pcie.library` is its only caller.
- `bcmpcie.library` (the library's name before 3.0) and `openpci.library`: forwarders, one jump per LVO; new code opens `pcie.library`.

**Finding the bridge** (`pcie.library/src/pcie_main.c`, first `LibOpen`): every device-tree node with `device_type = "pci"` whose `status` leaves it to drivers (`CDT_IsAvailable()`: neither disabled nor reserved; what is below such a bridge is skipped with it); for each of its `compatible` strings, less the vendor prefix, `OpenLibrary("<name>.hostbridge")` and `HBAttach(node)`. A module returns NULL for a node it does not drive. The RP1's bridge on a Pi 5 (pcie2) is Emu68's, and the PiStorm's bus stops when a driver takes it. An Emu68 whose tree has `guest-ranges` marks it reserved, and the bcm2712 module takes any other `brcm,bcm2712-pcie` it is offered. Emu68 26.0 marks nothing: there the module takes only the bridge whose registers `/emu68/bcm2712-pcie1` names, and returns NULL for every other one and without that node. Keep that test ahead of the first access to a register.

**The contract** (`hostbridge/include/libraries/pcihostbridge.h`): `struct PCIHostBridge` describes the bridge as data (outbound and inbound windows, bus range, MSI address and data base, number of message slots). An inbound window is the RAM a device reaches, with its 68k address in `pw_Virtual`; there is at least one, all at one offset. Configuration access is one call, `HBMapConfig()`, which returns a pointer the core reads and writes itself, valid until the next call, under `base->semaphore`. The structure can grow at its end: `pcie_read_bridge()` copies what the module's `hb_StructSize` covers into `ctrl->bridge` and leaves 0 in the rest, so modules built with any 3.0 header or later keep working (`HOSTBRIDGE_SIZE_MIN` never changes); read `ctrl->bridge`, and use `ctrl->module_bridge`, the module's own pointer, only for calls into it. A flag in `hb_Flags` that is not in `HOSTBRIDGE_FLAGS_KNOWN` refuses the bridge. Bus numbers in the hardware and in `HBMapConfig()` are the bridge's, from `hb_FirstBus` on; `pci_host_bus()` leads there from the library's. Interrupt sources are numbers: `PCIHB_INT_MSG(slot)` and `PCIHB_INT_PIN(devfn, pin)`. `hb_MsgBlock` is the device-tree node of an interrupt controller outside the bridge that can receive messages (the Pi 5's MIP), found by the module from `msi-parent`; `hb_MsgWindow` is the range of PCI addresses the bridge forwards to it. The core uses that controller only when the message address `interrupt.library` allocates lies in the window, and programs the address into the device unchanged. The core keeps what is PCI (pin swizzle, allocation of messages, MSI/MSI-X capability programming, which server serves which vector); the module keeps what is the bridge's (its interrupt lines, the library that serves them, the demux interrupt). The core's wrappers are in `pcie/include/pci_host.h`; nothing else in the core may include a module header.

**The Broadcom modules** share `hostbridge/brcmstb/` as sources, compiled once per module with that SoC's `brcm_soc.h` and its `const struct brcm_pcie_cfg brcm_pcie_soc`, so LTO folds the SoC's choices and neither binary carries the other's code. `brcm_pcie_attach()` is the bring-up as a list of named steps in Linux's order (`drivers/pci/controller/pcie-brcmstb.c`); what differs per SoC is a cfg hook or quirk, never an `if (soc)`.

**Source layout:** the generic core is `pcie/src/` (glob-compiled into the library); the library glue (entry point, LVO handlers, jump table) is `pcie.library/src/`.

**Key module roles:**

| Module | Role |
|---|---|
| `pcie.library/src/pcie_main.c` | Library entry point, host-bridge discovery, controller list, device list, jump table |
| `pcie.library/src/pcie_irq.c` | Interrupt LVOs: argument checks, `base->semaphore` for alloc/free/add/rem, errno → `PCIE_ERR_*`; `MaskIntVector`/`UnmaskIntVector` take no lock |
| `pcie/src/pci_auto.c` | BAR sizing and resource auto-configuration |
| `pcie/src/pci_irq.c` | Interrupt core: choice of type, servers, runtime mask (`pci_irq.h` holds the vocabulary and every core prototype) |
| `pcie/src/pci_msg.c` | Allocates messages and adds their servers. `pci_msg_choose()` selects the source once per controller: the bridge's slots (`HBAddIntServer(PCIHB_INT_MSG(slot))`), or `interrupt.library`'s `AllocInterruptMessages()` for `hb_MsgBlock`. Both give a `struct InterruptMessage`, kept in the device (`dev->active.messages[]`); the rest of the core does not know which source it is |
| `pcie/src/pcie_msi.c`, `pcie_msix.c`, `pci_int.c` | One interrupt type each: probe-time discovery and device programming |
| `pcie/src/pci_probe.c` | Bus enumeration |
| `hostbridge/brcmstb/brcmstb.c` | Broadcom STB bridge bring-up and shutdown, config window, MDIO |
| `hostbridge/brcmstb/brcmstb_windows.c` | The windows, for both modules. With `guest-ranges`: the inbound one from the DMA walk, the outbound ones from `ranges`. Without: the inbound one at PCI address 0, up to 2 GiB; each module finds its outbound one (`emu68,pci-mmio-*` on a Pi 4, `/emu68/bcm2712-pcie1` on a Pi 5). Also `hb_MsgBlock` with its window (`msi-parent`, and the `dma-ranges` record whose CPU address is that block's `reg`) |
| `hostbridge/brcmstb/brcmstb_irq.c` | Finds the bridge's interrupt lines (the MSI line and INTA to INTD) in its node and uses them through emu68-common's `intline.h`: `interrupt.library`, or `gic400.library` on an Emu68 without it. The MSI demux (slot bind/mask, dispatch ISR) |
| `hostbridge/brcmstb/brcmstb_lib.c` | A module's resident and its seven LVOs |
| `hostbridge/bcm2711/bcm2711.c` | BCM2711: device tree, resets (RGR1), VL805 firmware load in `HBBusReady` |
| `hostbridge/bcm2712/bcm2712.c` | BCM2712: device tree, the port of an Emu68 without `guest-ranges` (`bcm2712_describe_port_legacy()`), reset controller and rescal, PLL for 54 MHz, UBUS remap, QoS, CLKREQ# |
| `hostbridge/support/pci_dt.c` | `ranges`/`dma-ranges` iterator, for the BCM2711 module |
| `compat/src/` | The forwarders |

**`pci_dev.reserved`** is repurposed as a back-pointer to the internal `pci_device` struct. Do not overwrite it.

**VL805:** The VIA VL805 USB chip on Pi 4 needs firmware loaded via VideoCore mailbox (`mailbox.resource`) after the bus is enumerated: the firmware finds the chip by its PCI address (`bcm2711_bus_ready()` in `hostbridge/bcm2711/bcm2711.c`).

**VL805 link power:** the root port advertises no ASPM (`brcm_pcie_setup_root_port_late()` in `brcmstb.c`). The VL805 firmware
enables L0s and L1 on its own end (LnkCtl 0x43) and reports acceptable latencies of 0, the state
Linux had on the Pi 4 before RPi commit e6c33030b6e1. The link sits in L1 whenever it is idle.
Measured on a Pi 4 with LnkCtl 0x43, 0x42 and 0x40: no physical, data link or transaction layer
errors, MMIO reads at about 720 ns, one Recovery per L1 exit, no L0s seen from the root port.
Leave it as it is; it was not measured under USB traffic.

**AER on a running machine:** the status bits and the Header Log are sticky (`pci_aer.h`). After
a clear the Header Log keeps its old contents, as the specification allows: read it only while
the First Error Pointer is valid. The DevSta error bits are not sticky, so they describe this
boot only.

**BCM2711 windows** (`bcm2711_describe_inbound()`, `_outbound()`): `CDT_HasGuestRanges()` decides. With the flag the bridge gets the
tree's records as they are, and emu68-common's walks give the 68k addresses; a window the bridge
cannot make (size no power of two, PCI address no multiple of it, CPU address not 0, the MSI address
inside) refuses the bridge. What the bridge is programmed with (`pcie->inbound`) and what the core is
told (`pcie->reach`, the RAM in it) then differ. Without the flag the two `*_legacy()` functions do as
2.8 did. They go when no supported Emu68 lacks the flag. The rules: `docs/devicetree-contract.md`
of emu68-driver-stack.

**BCM2712 specifics** (all in `bcm2712.c`, each with the Linux function it follows): the bridge
is reset through the SoC's reset controller and the PHY calibration (rescal) is run even though
its done bit is already set, both found through the node's `resets`; PERST# is a register of the bridge, so it is never
written while the bridge is in reset (`BRCM_QUIRK_PERST_IN_BRIDGE`); the UBUS remap of the inbound
window is written whole (enabling it alone keeps the bootloader's address and misplaces all DMA);
CLKREQ# is ignored until the link is up and the reference clock is then driven always. An empty
slot is not an error there: the root port stays enumerated, PERST# asserted. Before a slot counts
as empty its power is switched off and on once and the link started again
(`slot_power_cycle`): a drive left powered with PERST# asserted for more than 15 to 30 s stops
answering, and AmigaOS starts later than that. The power enable is RP1 GPIO 28, written through
the RP1's atomic set/clear aliases, on a Pi 5 or a CM5 only (never tried on a CM5), only if the tree
does not mark the pin as taken, and only if the bootloader left it as an output that is on. The Pi 5's
tree does not say what the pin does; that is the one fact about the board in the module.

**Reading registers without a build:** ARexx `IMPORT()` on the Amiga reads them directly. On the
Pi 4, root complex registers at 0xF7500000 (little-endian); a device's configuration space through the
root complex's data window at +0x8000, after writing `bus << 20 | dev << 15 | fn << 12` to
EXT_CFG_INDEX (+0x9000). On the Pi 4 the VL805's BAR0 sat at 0xFA000000. ARexx `x2d()` is
signed 32-bit: compare addresses against decimal constants.

## Role

- `pcie.library` is a real AmigaOS dynamic library opened by name (`OpenLibrary("pcie.library", 3)`), shared by multiple consumers. It and the host-bridge modules are built ROM-able (no writable `.data`/`.bss`, enforced by the `ASSERT` in the shared module layout script, applied by `emu68_module_layout`).
- Consumers (e.g. `emu68-xhci-driver`, `lspci`) open it by name and link only against the SFD-generated headers (`Emu68PCIe::pcie_headers`), not a static archive.
- `openpci.library` and `bcmpcie.library` are thin shims that open `pcie.library` on first use and jump to the same LVO there: openpci the classic openpci calls (to -252), bcmpcie all of them (to -378).
- `pci_bus()` returns `EmuPCIeBus` while a bus is up. It has the value the old `BCM2711PCIeBus` had, so a 2.x binary's test still passes on any SoC.
- `lspci` is the standalone bring-up and debugging tool for enumeration and BAR assignment.

## Build Commands

Required installed dependencies: `emu68-common`, `emu68-gic400-library` and `emu68-interrupt-library` (its headers). The `mailbox.resource` client headers (VL805 firmware reload) come with the toolchain image. The top-level project builds `pcie_library` (`pcie.library`), `bcm2711_pcie_hostbridge` and `bcm2712_pcie_hostbridge`, `bcmpcie_library` and `openpci_library` (the forwarders), and `lspci`. The version of everything but `openpci.library` is the top `project()`'s; openpci's is in `compat/CMakeLists.txt`.

Build through the superbuild's container wrapper — never host `cmake` (build trees
are configured at `/work` inside the toolchain container), from the
`emu68-driver-stack` superbuild root:

```sh
./scripts/docker-build.sh --target emu68-pcie-library
```

Debug backend: `EMU68_CONFIGURE_ARGS="-DEMU68_DEBUG_BACKEND=serial" ./scripts/docker-build.sh`
(default `pistorm` | `serial` | `off`). Selected stack-wide via `emu68-common`; `serial` prints
through Exec `RawPutChar`, and every backend is ROM-able.

SFD headers are generated at build time by emu68-common's `emu68_sfd_headers()` (`Emu68CommonSfd.cmake`; target `pcie_library_sfd_headers`) from `sfd/pcie.sfd` and `sfd/pcihostbridge.sfd` into `build/pcie.library/generated/include`.

## SFD and Jump Table Discipline

- The SFD file (`sfd/pcie.sfd`) and the C jump table in `pcie.library/src/pcie_main.c` must stay in sync at all times; so must the trampolines and table in `compat/src/`, and `sfd/pcihostbridge.sfd` with the table in `hostbridge/brcmstb/brcmstb_lib.c`.
- LVO offset comments are documentation only but must reflect the actual position of each entry. Each slot is 6 bytes; LVOs run in steps of 6 (e.g. -30, -36, -42, …).
- When adding entries, append at the end of the table and assign the next available LVO. Update the section comment if starting a new group.
- **Default removal policy: do NOT remove an entry and renumber.** Instead, replace it with a null stub (`(APTR)LibStub_<Name>` or `(APTR)NULL`) and mark it reserved/deprecated in the SFD (e.g. `* RESERVED (was FooBar)`). Only renumber when explicitly asked to compact the table.
- If renumbering is explicitly requested: removing N entries shifts every following LVO by +6N. Update every subsequent LVO comment in both files, plus any section header comments (e.g. `* -288: Extended config space access`) so they match the new first entry in that group.
- Always verify SFD section header LVOs match the first function in that group after any change.

## Internal Device Model

- `struct pci_device` (internal, not public) carries a BAR cache: `header_type`, `bars_num`, and `bars[6]` (`struct pci_bar_info`). Populated during `pciauto_setup_device`; must not be reprobed at open time.
- **`PCIHBF_KEEP_SETUP`** (`pcie/src/pci_keep.c`): the counterpart of `pci_auto.c` for a bus the firmware has set up; `pci_auto_config_devices()` and `pci_probe_bus()` choose by `pci_keeps_setup()`. Nothing is assigned. It writes only: the sizing (decoding off, under `Disable()`, old values restored; so no `Kprintf` in there), MSI/MSI-X off, missing decode bits, and the bus master bit of PCI-to-PCI bridges. Bus numbers can have gaps. Both files fill the same BAR cache; change its rules in both. The RP1 on a Pi 5 must never be scanned this way: the Amiga's bus runs over it. `tests/hardware/firmware2712.c` tests it on the Pi 5's slot.
- **BAR sizes from the device tree** (`pcie/src/pci_tree.c`), only with `PCIHBF_KEEP_SETUP`: `pci_tree_read_sizes()` returns what sizing would have read, for all BARs of a device or for none, so `pci_keep.c` goes on the same way after either. A size from the tree is only as good as the checks in there; do not use one without them. The tree's bus numbers are not looked at: a device is found by its bridge's node and its devfn. `pci_bridge.c` reads a bridge's windows, for both files.
- `pci_addr_t` and `pci_size_t` have 64 bits (`CONFIG_SYS_PCI_64BIT`, on). The library places BARs below 4 GiB only (`pciauto_config_init()` leaves higher windows out); a window above is for looking up addresses already assigned. Constants such as `PCI_BASE_ADDRESS_MEM_MASK` have 32 bits: widened, they clear the upper half.
- `pci_bar_info.bar_response` is `pci_size_t`. Stores the raw PCI BAR sizing response including all flag bits. The old `size_mask` field has been removed.
- `pdev->base_address[i]` (openpci `struct pci_dev`) is already the 68K virtual MMIO pointer for BAR `i`, set from `idev->bars[i].virt_addr` by `pcie_make_pdev`. Do not call `pci_map_bar` or `pci_bus_to_virt` again at open time.
- `pdev->base_size[i]` stores `(ULONG)idev->bars[i].bar_response` — the raw sizing response with flags in the low bits (openpci convention: `actual_size = ~(base_size[i] & mask) + 1`). `PRM_MemoryFlags` reads `base_size[i] & 0xF`; `PRM_MemorySize` masks type bits before computing size.
- `bars_num` and `header_type` are set once in `pci_create_device` and must not be overwritten by `pci_bind_bus_devices` on the existing-device path.
- BAR slot index must be computed as `(bar_reg - PCI_BASE_ADDRESS_0) / 4`; do not use a `bar_nr` counter that increments only once per 64-bit BAR pair.
- `PRM_BoardOwner` in `LibSetBoardAttrsA`: sets `dev->owner` directly under semaphore. A non-NULL value only succeeds if `dev->owner == NULL` (returns FALSE otherwise); NULL always clears the owner unconditionally.

## Address Translation

- `LibLogicToPhysic` and `LibPhysicToLogic` handle two address spaces:
  - **BAR windows**: `virt_addr` ↔ `bus_addr` are both in the BAR cache; offset arithmetic applied directly.
  - **DMA RAM (Fast RAM)**: looked up in the controller's `PCI_REGION_SYS_MEMORY` regions with `pci_virt_to_bus` / `pci_bus_to_virt`; an address outside them gives NULL.
- Both functions return NULL when no `pci_dev` is supplied.
- `ctrl->dma_offset` (64 bits) leads from a 68k address of RAM to its bus address. It is computed once, from the inbound window the module reports, not from the tree: on an old Emu68 the tree states the firmware's window, which the module replaces. Drivers read it as `PRM_DMAOffset`. `LibLogicToPhysic` answers NULL for a bus address above 4 GiB, of RAM or of a BAR, and never a cut one.
- `PRM_DMAWindow` gives the bounds of the first inbound window, the one `dma_offset` comes from (`pcie_ctrl_dma_window()`). Clients cut the RAM they use to it with emu68-common's `dma_mem_limit()`; `pcie_limit_dma_pool()` does that for `base->dmaPool`, once, before anything is allocated from it.
- `PRM_PCIToHostOffset` is openpci's: from a PCI address in the memory window to the 68k's. It has nothing to do with DMA.
- `LibObtainPCIRegion` only searches MEM BARs; IO BARs (`bar->type == PCI_REGION_IO`) are skipped per spec: "This function can only gain access to memory mapped regions, not to IO mapped regions."

## Code Handling

- Be conservative with public PCIe API changes; `emu68-xhci-driver` and `emu68-nvme-driver` open `pcie.library` by name and depend on its LVO/SFD ABI; older builds reach the same table through `bcmpcie.library`. Adding/removing/reordering jump-table entries breaks resident consumers.
- The library is opened concurrently by multiple consumers — keep shared/global state safe under `base->semaphore`, and avoid baking in single-owner assumptions.
- SoC knowledge belongs in a host-bridge module. The core must build without any `hostbridge/` header but `libraries/pcihostbridge.h`.
- The BCM2711 module must keep behaving as 2.8 did (the Pi 4's VL805 and the CM4's slot depend on it) unless the task says otherwise.
- Licensing was audited against U-Boot/Linux provenance. Preserve existing file-level SPDX headers; do not overwrite the special non-GPL provenance on `hostbridge/brcmstb/bcm2711.h`.

## Validation

- Code changes: build, then `tests/run.sh host` (`tests/README.md`): the library's and the modules' own sources under vamos, on device trees of both kinds, and the code gates. No Amiga.
- Small changes can be validated in this repo alone.
- Changes to enumeration, BAR assignment, or MSI setup should be validated with both library consumers and `lspci` where possible.
- A change to `hostbridge/brcmstb/` affects both Pis: the PI5 loads its module from `LIBS:`, the CM4 needs a new Kickstart.
- Interface or behavior changes affecting xHCI should also be validated by rebuilding `emu68-xhci-driver`, preferably through `emu68-driver-stack`.