# emu68-pcie-library

> **Releases:** this component ships as part of the
> [emu68-driver-stack](https://github.com/rondoval/emu68-driver-stack) — the downloadable
> `.lha` and bundled documentation are published there. This repository is source-only
> and versioned via git tags.

PCIe bus support for AmigaOS running under [Emu68](https://github.com/michalsc/Emu68) on a
Raspberry Pi: the Pi 4, Pi 400 and Compute Module 4 (BCM2711), and the external PCIe connector of
the Pi 5 (BCM2712).

---

## Overview

`pcie.library` finds the devices on the Pi's PCI Express bus, gives each its memory windows
(BARs), and hands them to drivers with INTx, MSI or MSI-X interrupts through a typed,
multi-vector API (`AllocIntVectors`). `emu68-xhci-driver` uses it to reach the VIA VL805 USB 3.0
controller soldered onto every Raspberry Pi 4, and `emu68-nvme-driver` for NVMe drives.

The library itself knows no Pi. The hardware that connects the bus to the SoC, the PCIe *host
bridge*, is driven by a separate module per SoC:

| Module | Machines |
|---|---|
| `bcm2711-pcie.hostbridge` | Pi 4, Pi 400, CM4 |
| `bcm2712-pcie.hostbridge` | Pi 5, the external PCIe connector |

A module switches the port on, trains the link, and tells the library which address windows and
interrupts the bridge has. The library picks the module from the name the Pi's device tree gives
the bridge (`brcm,bcm2711-pcie` is `bcm2711-pcie.hostbridge`), so nothing is configured. On the
Pi 5 Emu68 keeps the port the RP1 chip hangs on, and the module leaves that one alone. A Pi 5
needs Emu68 26.0 or later.

All of these are AmigaOS libraries opened by name, shared by every driver that opens them, and
ROM-able (no writable `.data`/`.bss`): they work from `LIBS:` or built into a Kickstart.

Two more libraries exist for programs written against other names. Both only pass calls on to
`pcie.library`:

- `bcmpcie.library` is what `pcie.library` was called before 3.0. A driver built for 2.x keeps
  working through it.
- `openpci.library` offers the API of the Amiga PCI bridgeboards' library, for tools such as
  `identify.library`. It forwards the classic openpci calls but not this library's own
  extensions. It has not been tried with many openpci programs, so treat it as an aid, not as a
  replacement for every historical openpci setup. See [developer-guide.md](developer-guide.md)
  for the API and the shim's limits.

`lspci`, a tool that lists the bus, comes with the library.

**Do not mix with a 2.x `bcmpcie.library`.** That one is the whole driver under the old name; with
`pcie.library` beside it, two drivers would set up the same hardware. Installing 3.0 replaces it
with the forwarder. The same goes for `xhci.device` 3.x and older, which had this code linked in.

---

## Installation

The [emu68-driver-stack](https://github.com/rondoval/emu68-driver-stack) Installer does this. By
hand:

| File | Destination |
|---|---|
| `pcie.library` | `LIBS:` |
| `bcm2711-pcie.hostbridge`, `bcm2712-pcie.hostbridge` | `LIBS:` (the one for your Pi is enough) |
| `bcmpcie.library` | `LIBS:` (for drivers built before 3.0; replace a 2.x copy in any case) |
| `openpci.library` | `LIBS:` (optional, see below) |
| `lspci` | `C:` (optional) |

> **Note:** do **not** install `openpci.library` on a system that has a real PCI expansion
> board (Mediator, Prometheus, G-REX, …): that board's own library has the same name.

The modules also need a library that serves interrupts. They use `interrupt.library` (version 2)
on an Emu68 that carries it, and `gic400.library` on every other; Emu68 carries that one since
1.1.0-beta.1. Either is already loaded when AmigaOS starts. With neither the bus still works, but
no device gets an interrupt.

**Message interrupts (MSI, MSI-X) on a Pi 5.** The Pi 5 has a separate interrupt controller for
the messages of the devices on the external connector, the MIP. `pcie.library` uses it if both of
these are present when the library starts:

- `interrupt.library` 2.1 or later, with the MIP's driver `bcm2712-mip.intc` in `LIBS:`;
- an Emu68 whose device tree has a window from the bridge to the MIP (a record in the bridge's
  `dma-ranges`).

Otherwise the bridge receives the messages itself, as it always does on a Pi 4 and a CM4, and the
debug log gives the reason. The choice is the same for all devices. With the MIP, every message has
an interrupt line of its own, and a device gets at most 8 messages. The bridge has 32 messages that
share one line. `lspci` prints which of the two receives a device's messages.

For a Kickstart, put in `pcie.library` and your Pi's module; the forwarders are not needed there.

---

## lspci — bus diagnostic tool

`lspci` is a standalone AmigaOS CLI tool that opens `pcie.library`, walks the
enumerated device list, and prints a concise summary of every device it discovers.
In its default mode it then follows with configuration-space, capability, bridge,
and BAR details that are useful during hardware bring-up.

```
C:lspci
```

Sample verbose output captured on a Raspberry Pi 4:

```
Bus 0 Dev 0 Func 0: Vendor 14E4 Device 2711 Class 06:04:00
  Class = 06:04:00 (rev 20)
  Command = 0x0006, Status = 0x0010
  Capability Pointer = 0x48
  Interrupt Line = 0x01, Pin = 0x01
  Header Type = 0x01 (PCI-to-PCI Bridge)
    Bridge bus numbers: primary=0 secondary=1 subordinate=1 sec_latency=0
    Bridge I/O range: type=0 base=0x00000000 limit=0x00000FFF
    Bridge memory range: base=0xC0000000 limit=0xC00FFFFF
    Bridge prefetchable memory range (64-bit): base=0x00000000FFF00000 limit=0x00000000000FFFFF
    Secondary status = 0x0000, Bridge control = 0x0000

    Standard PCI capabilities:
      off=0x48 id=0x01 (Power Management) next=0xAC
        dword0=0x4813AC01 dword1=0x00002008
      off=0xAC id=0x10 (PCI Express) next=0x00
        dword0=0x00420010 dword1=0x00008002
        PCIe Flags=0x0042

    PCIe extended capabilities:
      off=0x100 id=0x0001 (Advanced Error Reporting) ver=1 next=0x180
        dword0=0x18010001 dword1=0x00000000
      off=0x180 id=0x000B (Vendor-Specific) ver=1 next=0x240
        dword0=0x2401000B dword1=0x02800000
      off=0x240 id=0x001E (L1 PM Substates) ver=1 next=0x000
        dword0=0x0001001E dword1=0x0028081F

Bus 1 Dev 0 Func 0: Vendor 1106 Device 3483 Class 0C:03:30
  BAR0: addr=0xFA000000 size=0xFFFFF000
  Class = 0C:03:30 (rev 01)
  Command = 0x0146, Status = 0x0010
  Capability Pointer = 0x80
  Interrupt Line = 0x01, Pin = 0x01
  Header Type = 0x00 (Endpoint)

    Standard PCI capabilities:
      off=0x80 id=0x01 (Power Management) next=0x90
        dword0=0x89C39001 dword1=0x00000000
      off=0x90 id=0x05 (MSI) next=0xC4
        dword0=0x0084C405 dword1=0x00000000
        MSI: ctl=0x0084 addr_lo=0x00000000
      off=0xC4 id=0x10 (PCI Express) next=0x00
        dword0=0x00020010 dword1=0x00008001
        PCIe Flags=0x0002

    PCIe extended capabilities:
      off=0x100 id=0x0001 (Advanced Error Reporting) ver=1 next=0x000
        dword0=0x00010001 dword1=0x00000000
```

For scripts or log scraping, `QUIET/S` switches to a one-line-per-device format:

```
C:lspci QUIET
```

Sample quiet output:

```
0:00.0 vendor=14E4 device=2711 class=06:04:00 owner=-
1:00.0 vendor=1106 device=3483 class=0C:03:30 owner=- bar0=0xFA000000,0xFFFFF000
```

Use `lspci` to verify that:
- The PCIe link is up. If only the bridge itself (bus 0) appears, the link did not train. On a
  Pi 4 or CM4 that stops the library from opening at all; on the Pi 5, where the port is a slot
  that may be empty, the library opens and shows the bridge alone.
- BAR assignments are non-zero in the detailed output (a zero base address means
  auto-config did not run).
- The VL805 (or your target device) is visible at the expected BDF.

---

## Repository layout

```
pcie.library/       pcie.library: the library glue
  include/          Public headers (pcie.h, pcie_errors.h, openpci.h, pcitags.h, pci_irq.h, ...)
  src/              Lifecycle, finding the host bridges, the LVOs

pcie/               The generic PCI engine behind the LVOs (not a public API)
  include/pci_host.h      Its calls into the host-bridge module
  src/
    pci_probe.c             Bus and device enumeration
    pci_auto.c              BAR / resource auto-configuration
    pci_bar.c               BAR management helpers
    pci_capability.c        PCI capability list traversal
    pci_io.c                Config-space read/write
    pci_irq.c               Interrupt core: type choice, servers, runtime mask
    pci_msg.c               Message allocation: from the bridge's slots, or from interrupt.library
    pcie_msi.c              MSI capability programming (multi-message)
    pcie_msix.c             MSI-X capability + table programming
    pci_int.c               INTx: pin routing, command-register enable
    pci_aer.c               Stale error records at start
    pci_lookup.c            Vendor / device ID look-up table

hostbridge/         The host-bridge modules
  include/libraries/pcihostbridge.h   What a module gives the library
  support/          Device-tree helpers linked into each module
  brcmstb/          The Broadcom STB bridge both Pis have (after Linux's pcie-brcmstb.c):
                    bring-up, windows, MSI demux, and the modules' library glue
  bcm2711/          What the BCM2711 does its own way, and the Pi 4's VL805 firmware load
  bcm2712/          What the BCM2712 does its own way

compat/             bcmpcie.library and openpci.library: forwarders, one source

sfd/                pcie.sfd (the library's functions and LVOs), pcihostbridge.sfd (a module's)

lspci/              Standalone AmigaOS CLI diagnostic tool

tests/              Host tests: the sources above under vamos, on device trees (tests/README.md)
```

---

## Dependencies

| Package | Where | Purpose |
|---|---|---|
| `Emu68Common` | `emu68-common` | Pool allocators, `_SNPrintf`, shared utilities |
| `GIC400` | `emu68-gic400-library` | ARM GIC-400 interrupt controller, used by the host-bridge modules where there is no `interrupt.library` |
| `InterruptLibrary` | `emu68-interrupt-library` | `interrupt.library` 2.1, used by `pcie.library` and the host-bridge modules. Headers only |

All listed dependencies must be installed before building this project. The `mailbox.resource`
client headers the BCM2711 module uses for the VL805 firmware load (`<proto/mailbox.h>`) come with
the toolchain image (amiga-build-container).

---

## Building

```sh
cmake -S . -B build \
   -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain.cmake \
   -DCMAKE_PREFIX_PATH=/path/to/emu68-driver-stack \
   -DCMAKE_INSTALL_PREFIX=/path/to/emu68-driver-stack
cmake --build build
cmake --install build
```

Debug backend: append `-DEMU68_DEBUG_BACKEND=serial` (default `pistorm` | `serial` | `off`),
selected stack-wide via `emu68-common`. `serial` routes debug to the serial port through Exec
`RawPutChar` (the `kprintf` path); `off` compiles debug out. Every backend is ROM-able.

Recommended workflow: install `emu68-common`, `emu68-gic400-library`, `emu68-interrupt-library`, and this package into the same prefix.

If you keep dependencies in separate install trees instead, set `CMAKE_PREFIX_PATH` to the `emu68-common`, `emu68-gic400-library` and `emu68-interrupt-library` install prefixes.

The CMake package `Emu68PCIe` is then importable by downstream projects:

```cmake
find_package(Emu68PCIe 3.0 REQUIRED)
target_link_libraries(my_driver PRIVATE Emu68PCIe::pcie_headers)
```

---

## Roadmap

- [ ] Exercise the `openpci.library` shim with more existing openpci-aware software
- [ ] Test multi-driver bus sharing beyond the current xhci.device use case
