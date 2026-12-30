# pcie.library — Driver Developer Guide

This guide covers using `pcie.library` to write an AmigaOS driver for a PCIe device on a
Raspberry Pi under Emu68: a Pi 4, Pi 400 or Compute Module 4 (CM4), or the external PCIe
connector of a Pi 5.  It is aimed at driver authors rather than end users.  The Raspberry Pi 4
has a VIA VL805 USB 3.0 controller hardwired to the PCIe bus.  The CM4 and the Pi 5 expose the
bus on a connector; common uses include NVMe storage (as on PiStorm32-lite) and other PCIe
endpoints.

Until 3.0 the library was called `bcmpcie.library`.  That name still exists as a forwarder
(§14), and the headers `<libraries/bcmpcie.h>` and `<libraries/bcmpcie_errors.h>` include the
new ones, but `proto/bcmpcie.h` is gone: new code includes `proto/pcie.h`.

For installation and build instructions see [README.md](README.md).
The bundled `lspci` command described there is also the quickest way to confirm
that enumeration, BAR assignment, and capability discovery are behaving as
expected before you start debugging a driver.  §16 is for a different reader: someone adding
support for another PCIe host bridge.

---

## API tier labels

Every function in this guide is tagged with one of three labels to indicate which library
must be open to call it and whether it is forwarded by the `openpci.library` shim:

| Label | Description | LVO range | `openpci.library` forwards it? |
|---|---|---|---|
| **[openpci]** | Classic openpci-compatible API | -30 to -192 | Yes |
| **[openpci v3]** | Tag-based openpci v3 additions | -204 to -252 | Yes |
| **[pcie extension]** | This library's own calls, not in the openpci shim | -258 and beyond | **No** |

New drivers should open `pcie.library` directly to access the full API.
`openpci.library` is a compatibility shim for existing binaries that already open it by
name.  It is mainly intended for openpci-aware tooling and compatibility probes;
driver compatibility with historical third-party binaries should still be
validated case by case.

---

## 1. Hardware Context

### Architecture

A Raspberry Pi has one PCIe root port for devices, driven by a Broadcom STB PCIe bridge inside
the SoC (BCM2711 on the Pi 4 and CM4, BCM2712 on the Pi 5).  On the Raspberry Pi 4 the bus
topology is fixed by the board:

```
Root Port (BCM2711 STB PCIe, bus 0)
  └─ Bus 0, Device 0 — PCIe-to-PCIe bridge (14e4:2711)
       └─ Bus 1, Device 0 — endpoint device
                            (VL805 USB 3.0, hardwired on RPi4)
```

On the CM4 the port is on the high-density connector, on the Pi 5 on the FPC connector; any
endpoint or downstream bridge may be attached there.  (The Pi 5 has a second bridge, to its RP1
I/O chip.  Emu68 runs that one itself and the library never sees it.)

`pcie.library` is the same on every Pi.  What differs between the SoCs is in a *host-bridge
module*, a small library per SoC (`bcm2711-pcie.hostbridge`, `bcm2712-pcie.hostbridge`) that
`pcie.library` finds through the device tree and loads by itself; a driver never opens one.

The library and its module handle bridge bring-up, link negotiation, bus enumeration, BAR
allocation and, on a Pi 4, the VL805 firmware load entirely inside `LibOpen()`.  By the time
`OpenLibrary()` returns the entire bus is configured and every `pci_dev` is ready to use.

### Advantages over classic Amiga PCI boards

- **MSI instead of shared IRQ lines.**  The bridge's MSI delivers per-device vectored interrupts
  — no sharing, no polling, lower latency.  INTx remains available and, unlike MSI, can be
  shared between functions (see §9).
- **PCIe bandwidth.**  The BCM2711 negotiates up to PCIe Gen 2 ×1 (~500 MB/s), the BCM2712
  Gen 2 by default and Gen 3 when the Pi's `config.txt` asks for it,
  versus the 133 MB/s ceiling of a 32-bit 33 MHz PCI bus.
- ** DMA in both directions.**  The PCIe engine can read from and write to Fast
  RAM directly — no bounce buffers required.  A PCIe card writing to Fast RAM works as
  expected; the library handles address translation transparently.

### Limitations

- **Single root port.**  There is one PCIe port.  On the Raspberry Pi 4 the downstream
  topology is fixed by the board (bridge + VL805).  On the CM4 and the Pi 5 any endpoint may
  be attached.  No variant supports hotplug.

- **A missing device.**  On a Pi 4 or CM4 a link that does not come up makes `OpenLibrary()`
  fail.  On the Pi 5 the port is a slot that may be empty: the library opens and shows the
  root port alone.  Either way, find your device before you count on it.

- **No IO space — hardware limitation.**  The Broadcom bridge has no IO aperture;
  IO BARs are not assigned.

- **Two layers of address translation.**  PCIe MMIO windows are placed at high ARM physical
  addresses by the PCIe bus mapping.  The ARM MMU then maps them into the 32-bit address
  space.

---

## 2. Library Lifecycle

### Opening

Open `pcie.library` by name, version 3 (the first under this name):

```c
#define __NOLIBBASE__
#define PCIE_BASE_NAME pcielibBase
#include <proto/pcie.h>
#include <libraries/openpci.h>

struct Library *pcielibBase = OpenLibrary("pcie.library", 3);
if (pcielibBase == NULL)
    return ERROR_NO_LIBRARY;
```

The open fails when the machine has no PCIe bus the library can bring up: no Emu68, no
host-bridge module for this Pi in `LIBS:` or the Kickstart, or (Pi 4, CM4) no link.  Debug
builds say which on the serial log.

`pci_bus()` **[openpci]** returns non-zero while a bus is up, which after a successful open it
is.  The value is `EmuPCIeBus` (`<libraries/pcie.h>`), one of openpci.library's bus-type flags;
it matters only to programs written for that library.  It equals the `BCM2711PCIeBus` that
2.x returned, so an old test for that flag still passes, on any Pi.

Multiple drivers can call `OpenLibrary()` concurrently — the library reference-counts
opens and shares a single initialised bus state.

### Closing

```c
CloseLibrary(pcielibBase);
pcielibBase = NULL;
```

Release any device ownership (see §6) and memory before closing.

---

## 3. Device Discovery

### [openpci] — Iterate by class or ID

```c
/* Find first xHCI controller (class 0x0C0330) */
struct pci_dev *pd = pci_find_class(0x0C0330, NULL);   /* LVO -96  */

/* Find next one (for multi-unit drivers) */
struct pci_dev *pd2 = pci_find_class(0x0C0330, pd);

/* Find by vendor/device ID */
struct pci_dev *vl805 = pci_find_device(0x1106, 0x3483, NULL);  /* LVO -90 */

/* Find by BDF */
struct pci_dev *byBDF = pci_find_slot(1, (0 << 3) | 0);  /* bus 1, dev 0, fn 0, LVO -102 */
```

All three functions return `NULL` when no (further) match is found.  Pass the previous
result as `prev` to continue iterating.  The device list is not an Exec list — do not use
`NEXTNODE()` or similar.

### [openpci v3] — Tag-based search with `FindBoardA()`

```c
#include <libraries/pcitags.h>
#include <utility/tagitem.h>

struct TagItem searchTags[] = {
    { PRM_Class,  0x0C0330 },
    { TAG_DONE,   0        }
};
struct pci_dev *pd = FindBoardA(NULL, searchTags);   /* LVO -204 */
```

`FindBoardA()` accepts these tags as search criteria: `PRM_Vendor`, `PRM_Device`,
`PRM_Class`, `PRM_SubClass`, `PRM_Interface`, `PRM_Revision`, `PRM_SubsysVendor`,
`PRM_SubsysID`, `PRM_BusNumber`, `PRM_SlotNumber`, and `PRM_FunctionNumber`.
Pass the previous result as `prev` to iterate.  The varargs wrapper is `FindBoard()`.

---

## 4. Device Attributes

### [openpci v3] — `GetBoardAttrsA()` / `SetBoardAttrsA()`

```c
ULONG vendorID, deviceID, bar0addr, bar0size, bar0flags;
struct TagItem getTags[] = {
    { PRM_Vendor,       (ULONG)&vendorID   },
    { PRM_Device,       (ULONG)&deviceID   },
    { PRM_MemoryAddr0,  (ULONG)&bar0addr   },
    { PRM_MemorySize0,  (ULONG)&bar0size   },
    { PRM_MemoryFlags0, (ULONG)&bar0flags  },
    { TAG_DONE, 0 }
};
GetBoardAttrsA(pd, getTags);   /* LVO -210 */
/* varargs: GetBoardAttrs(pd, PRM_Vendor, &vendorID, ..., TAG_DONE) */
```

The full set of tags:

| Tag | Access | Description |
|---|---|---|
| `PRM_Vendor` | R | PCI vendor ID |
| `PRM_Device` | R | PCI device ID |
| `PRM_Revision` | R | Revision byte |
| `PRM_Class` | R | Class code (base<<16, sub<<8, prog-if) |
| `PRM_SubClass` | R | Subclass byte |
| `PRM_Interface` | R | Programming interface byte |
| `PRM_HeaderType` | R | PCI header type |
| `PRM_SubsysVendor` | R | Subsystem vendor ID |
| `PRM_SubsysID` | R | Subsystem ID |
| `PRM_BusNumber` | R | PCI bus number |
| `PRM_SlotNumber` | R | Device (slot) number |
| `PRM_FunctionNumber` | R | Function number |
| `PRM_InterruptLine` | R | IRQ line from config space |
| `PRM_InterruptPin` | R | IRQ pin from config space |
| `PRM_MemoryAddr0..5` | R | 68K virtual MMIO base address for BAR 0–5 |
| `PRM_MemorySize0..5` | R | Decoded BAR size in bytes |
| `PRM_MemoryFlags0..5` | R | Low 4 bits of the raw BAR sizing response (type/prefetchable) |
| `PRM_ROM_Address` | R | 68K address of mapped ROM BAR, or 0 |
| `PRM_ROM_Size` | R | ROM BAR sizing response |
| `PRM_ConfigArea` | R | Base of config space window |
| `PRM_PCIMemWindowLow` | R | PCI bus address of low end of memory window; 0 if the bridge has none below 4 GiB |
| `PRM_PCIMemWindowHigh` | R | PCI bus address of high end of memory window; 0 if the bridge has none below 4 GiB |
| `PRM_LegacyIOSpace` | R | Always NULL (0) on the Pis — IO space is not mapped |
| `PRM_PCIToHostOffset` | R | What to add to a PCI address in the memory window (`PRM_PCIMemWindowLow` to `High`, where the BARs are) to get its 68K address; 0 without such a window. Not for DMA |
| `PRM_DMAOffset` | R | **[pcie extension]** What to add to the 68K address of a byte of RAM to get the address the device uses for it. **64 bits:** `ti_Data` points to 8 bytes (see §10). In `<libraries/pcie.h>` |
| `PRM_DMAWindow` | R | **[pcie extension]** Which RAM the device reaches. `ti_Data` points to two `ULONG`s: the first 68K address and the end, exclusive (see §10). In `<libraries/pcie.h>` |
| `PRM_MessageController` | R | **[pcie extension]** The name of the hardware that receives the device's MSI and MSI-X messages, for display: `ti_Data` points to a `CONST_STRPTR`. It is the host bridge's name, or the device-tree node of a separate interrupt controller (`msi-controller@1000131000` on a Pi 5). `lspci` prints it. In `<libraries/pcie.h>` |
| `PRM_BoardOwner` | **R/W** | `struct Node *` of the driver that owns the device (see §6) |

`PRM_MemorySize*` differs from `struct pci_dev.base_size[]`: the tag API returns the
already-decoded BAR size, while `base_size[]` preserves the raw sizing response and
flag bits from enumeration.
---

## 5. `struct pci_dev` Fields

The `struct pci_dev` (from `<libraries/openpci.h>`) exposes the most commonly needed
fields directly.  All addresses are 68K virtual pointers:

```c
struct pci_dev {
    void            *bus;           /* unused */
    struct pci_dev  *next, *pred;   /* linked list — NOT an Exec list */
    UBYTE            devfn;         /* (device << 3) | function */
    UBYTE            kludgefill;
    UWORD            vendor, device;
    ULONG            devclass;      /* (base<<16, sub<<8, prog-if) */
    ULONG            hdr_type;
    UWORD            master;
    ULONG            irq;
    ULONG            base_address[6]; /* 68K virtual MMIO pointers, pre-mapped */
    ULONG            base_size[6];    /* raw BAR sizing response; flags in low 4 bits */
    ULONG            rom_address, rom_size;
    void            *reserved;
    UBYTE           *legacy_io;       /* NULL on the Pis (IO space unavailable) */
    struct Node     *owner;           /* set by PRM_BoardOwner */
};
```

`base_address[i]` is already a ready-to-use 68K virtual pointer.  Do not call any
mapping function on it again.

To decode `base_size[i]`:

```c
ULONG raw   = pd->base_size[0];
ULONG flags = raw & 0xF;            /* PCI BAR type bits */
ULONG size  = raw ? (~raw + 1) : 0; /* only valid for 32-bit non-prefetchable MEM */
/* For full decoding: mask off the type bits appropriate to the BAR type first */
```

---

## 6. Exclusive Device Ownership

`PRM_BoardOwner` **[openpci v3]** is an advisory per-device ownership marker — a
`struct Node *` stored in the `pci_dev`.  Pass a Node that stays valid for as long as you
hold the device and whose `ln_Name` names the driver: your device or library base is the
natural choice (`lspci` prints that name).  Do not pass `FindTask(NULL)`: the task that
opens a device first may exit while the driver stays loaded.  The library enforces exclusivity only on
`SetBoardAttrsA(PRM_BoardOwner, …)` itself: a non-NULL `owner` cannot be overwritten by
a second caller.  No other library call checks the owner field; callers must cooperate.

### Claiming

```c
if (!SetBoardAttrs(pd, PRM_BoardOwner, (ULONG)&base->device.dd_Library.lib_Node, TAG_DONE))
{
    /* Device already owned by another driver */
    return IOERR_UNITBUSY;
}
```

`SetBoardAttrsA()` returns FALSE and leaves `owner` unchanged if it is already non-NULL.

### Releasing

```c
SetBoardAttrs(pd, PRM_BoardOwner, 0UL, TAG_DONE);
```

Setting `0UL` always clears the owner unconditionally.  Release in every error path and
in the unit close path before calling `CloseLibrary()`.

---

## 7. BAR Access

### Direct access via `base_address[]`

The library maps all BARs during initialisation.  `pd->base_address[i]` is a valid 68K
virtual pointer to the start of BAR `i` on entry to your open function:

```c
volatile struct device_regs *regs =
    (volatile struct device_regs *)pd->base_address[0];
```

Never call `pci_bus_to_virt()` or any equivalent — the mapping is already done.

### [openpci v3] — `ObtainPCIRegion()` / `ReleasePCIRegion()`

In the original openpci API these functions map an arbitrary PCI bus address range into
the CPU address space.  On the Pis there is no runtime remapping — MMIO windows are
established once during enumeration.  `ObtainPCIRegion()` resolves a PCI bus address by
searching the device's MEM BAR windows for one that contains it and returns the
corresponding 68K virtual pointer.  If the bus address falls outside all mapped MEM BARs,
it returns NULL.

The primary use case is when you have a PCI bus address from a device descriptor and need
the CPU-side pointer:

```c
/* pci_bus_address is a PCI bus address pointing into one of the device's BARs */
APTR ptr = ObtainPCIRegion(pd, pci_bus_address, size);  /* LVO -246 */
if (!ptr)
    return ERROR_BAD_ADDRESS;
/* … use ptr … */
ReleasePCIRegion(pd, ptr);   /* LVO -252; no-op, call for future compat */
```

`ObtainPCIRegion()` only works for **memory-mapped BARs**.  IO BARs are skipped.
`ReleasePCIRegion()` is a no-op: BAR MMIO windows are permanent for the life of the library.

---

## 8. Config Space

### [openpci] — Standard (offsets 0x00–0xFF)

```c
UBYTE rev      = pci_read_config_byte(PCI_REVISION_ID, pd);     /* LVO -108 */
UWORD cmd      = pci_read_config_word(PCI_COMMAND, pd);         /* LVO -114 */
ULONG classcode = pci_read_config_long(PCI_CLASS_REVISION, pd); /* LVO -120 */

pci_write_config_word(PCI_COMMAND, cmd | PCI_COMMAND_MASTER, pd); /* LVO -132 */
```

The `reg` argument is a `UBYTE`, so the maximum addressable offset is 0xFF.

### [pcie extension] — Extended config space (offsets 0x100+)

PCIe extended capabilities live above offset 0x100.  Use the extended functions which
take a `ULONG` register argument:

```c
ULONG extcap = ReadExtConfigLong(0x100, pd);   /* LVO -300 */
WriteExtConfigByte(0x10C, 0x01, pd);           /* LVO -306 */
```

All six variants follow the same register ordering as the standard functions.

---

## 9. Interrupts

### Bus mastering

`pci_set_master()` **[openpci]** enables the `PCI_COMMAND_MASTER` bit.  It is required
when using MSI/MSI-X (message delivery depends on the device being a bus master) and for
DMA.  Call it before allocating interrupt vectors:

```c
pci_set_master(pd);   /* LVO -144 */
```

### [pcie extension] — Interrupt vectors (preferred API)

The driver chooses the interrupt type and how many vectors it wants.  `AllocIntVectors()`
reserves vectors of the **best allowed type in priority order MSI-X → MSI → INTx**, where
`flags` is any combination of `PCI_IRQ_MSIX`, `PCI_IRQ_MSI`, `PCI_IRQ_INTX` (or
`PCI_IRQ_ALL_TYPES`) from `<libraries/pcie.h>`, which `proto/pcie.h` includes.  A
type is attempted only when its bit is set, so omitting a bit disables it — e.g. drop
`PCI_IRQ_MSIX` to forbid MSI-X, or pass `PCI_IRQ_INTX` alone to force the legacy line.  It returns the number of vectors
actually reserved (≥ `min`), or a negative `PCIE_ERR_*` code on failure (see *Error codes*
below).

```c
struct Interrupt isr0;
isr0.is_Node.ln_Type = NT_INTERRUPT;
isr0.is_Node.ln_Name = "mydriver_isr";
isr0.is_Data         = unit;
isr0.is_Code         = (APTR)my_isr;

LONG n = AllocIntVectors(pd, 1, 1, PCI_IRQ_ALL_TYPES);   /* LVO -342 */
if (n < 1)
    return ERROR_INTERRUPT;

ULONG itype = GetIntVectorType(pd);   /* LVO -378: PCI_IRQ_MSIX/_MSI/_INTX */

/* Attach a server per vector (one each); this also opens that vector. */
if (AddIntVectorServer(pd, 0, &isr0) != PCIE_OK) {  /* LVO -354 (vector index, isr) */
    FreeIntVectors(pd);
    return ERROR_INTERRUPT;
}
```

For multiple MSI-X vectors (e.g. one per queue), request a range and install a server for
each.  `AllocIntVectors` returns how many it actually got:

```c
LONG nvec = AllocIntVectors(pd, 1, NUM_QUEUES, PCI_IRQ_MSIX);
for (ULONG v = 0; v < (ULONG)nvec; v++)
    AddIntVectorServer(pd, v, &unit->qisr[v]);
```

Tear down in reverse: remove each server, then free the allocation
(`FreeIntVectors` removes any server that is still attached):

```c
RemIntVectorServer(pd, 0, &isr0);     /* LVO -360 */
FreeIntVectors(pd);                   /* LVO -348 */
```

### Quieting the interrupt from the server

The usual pattern: the interrupt server masks the source and signals the driver task; the
task drains the device and unmasks.  A source that stays masked while the task works
coalesces a burst into one interrupt.  Where to mask depends on the interrupt type:

- **MSI / MSI-X** — `MaskIntVector()` in the server, `UnmaskIntVector()` in the task.  The
  vector is masked where the message is received, in the host bridge or in the interrupt
  controller, not at the device.  No PCIe transaction is needed.  A message that arrives while
  masked stays pending and fires on unmask.  This is
  what `nvme.device` does; prefer it to a device mask register that the device's spec
  forbids in MSI-X mode (NVMe INTMS/INTMC).
- **INTx** — mask at *your device's* own mask register, which deasserts the pin
  (`nvme.device`: INTMS/INTMC).  `MaskIntVector()` on INTx writes
  `PCI_COMMAND.INTX_DISABLE`, a config-space access: **task context only**, never from the
  server.
- A device mask register that gates every interrupt type works everywhere
  (`xhci.device`: IMAN).

`MaskIntVector()` / `UnmaskIntVector()` do **not** acquire the library semaphore.  Both
return TRUE, or FALSE for a bad vector index.

```c
/* Interrupt server (MSI/MSI-X) */
MaskIntVector(pd, 0);                          /* LVO -366 */
Signal(unit->task, 1UL << unit->irq_signal);
return 1;

/* Task, after draining the device */
UnmaskIntVector(pd, 0);                        /* LVO -372 */
```

#### Writing an INTx server for a shared line

An INTx line can carry more than one function: the pin swizzle maps the whole device tree onto
four lines, so two devices can land on the same one.  What happens then depends on the library
that serves the bridge's interrupts:

- **`interrupt.library`** (an Emu68 that carries it) takes several servers on a line, and
  **every server on the line is called for every interrupt on it**.
- **`gic400.library`** (every other Emu68) takes one server per interrupt, so the second device
  on a line is refused with `PCIE_ERR_BUSY` and a server is only ever called for its own device.

Write an INTx server for the first case; it costs nothing where lines stay exclusive:

- Test a register of **your own device** first and return "not handled" unless it raised the
  interrupt.  Config space is not reachable from an interrupt server (on bus ≥ 1 it is an
  index/data pair), so the test has to be a memory-mapped device register — `xhci.device` reads
  `USBSTS`, `nvme.device` looks for a fresh completion-queue entry.
- "Not handled" means returning with the **Z flag set**, per `exec.library/AddIntServer`.
  Returning 0 from C normally produces that, but check the disassembly: the autodoc warns that
  a compiler epilogue can leave the flag set from something else.
- **The answer has to be right.**  `interrupt.library` counts the interrupts that no server of
  a line claimed.  After 1000 of them within a second it takes the line for one that nobody
  clears, disables it and says so in the debug log.  A server that handles its device and still
  answers "not handled" loses its interrupt that way.
- `MaskIntVector()` needs no change of habit: it gates your device only, so it quiets your
  contribution and leaves the rest of the line asserted.
- The servers of a line are called in the order of their `ln_Pri`, highest first, and every
  one ahead of the device that raised the interrupt pays its own device-register read — so
  give a busy device the higher priority.

`interrupt.library`'s autodoc (`interrupt.doc`, "--background--") has the full contract.  MSI
and MSI-X vectors are device-private and are never shared, so none of this applies to them.

### [obsolete] — `EnableMSI` / `pci_add_intserver`

The older calls remain for backward compatibility but are **single-vector and select MSI
or INTx only — never MSI-X**.  New code should use `AllocIntVectors()`.  Equivalences:
`EnableMSI()`+`pci_add_intserver()` → `AllocIntVectors(pd,1,1,PCI_IRQ_MSI|PCI_IRQ_INTX)`+
`AddIntVectorServer(pd,0,isr)`; `MaskMSI`/`UnmaskMSI` → `MaskIntVector`/`UnmaskIntVector`;
`pci_rem_intserver`+`DisableMSI` → `RemIntVectorServer`+`FreeIntVectors`.

### Error codes

The `LONG`-returning interrupt and reset calls — `AllocIntVectors`,
`AddIntVectorServer`, the obsolete `EnableMSI`, and `FLR` (§12) — report a typed
code from `<libraries/pcie_errors.h>`: `PCIE_OK` (0) on success, or a negative
`PCIE_ERR_*` (`_INVAL`, `_BUSY`, `_NODEV`, `_NOTSUPP`, `_NOMEM`, `_IO`).
`AllocIntVectors` instead returns the positive vector count on success.  Failures
are always negative, so a `< 0` test (or `< 1` for `AllocIntVectors`) is
sufficient — the specific code is only for diagnostics.  `pcie_strerror(code)`
returns a static string for debug logging (header-only; not a library entry
point).

---

## 10. DMA Memory

A device reaches the Pi's RAM directly, with no bounce buffers.  The address it uses for a byte
is the 68K's address plus an offset that is the same for all the RAM it reaches.  The offset is
0 on every Pi so far, but ask for it: a driver that assumes 0 has the device read and write the
wrong memory on a machine where it is not.

### [pcie extension] — The DMA offset

```c
#include <libraries/pcie.h>
#include <types.h>              /* emu68-common: bus_addr_t, 64 bits */

bus_addr_t dmaOffset = 0;       /* what a pcie.library without the tag leaves */
GetBoardAttrs(pd, PRM_DMAOffset, (ULONG)&dmaOffset, TAG_DONE);

bus_addr_t busAddr = (ULONG)buffer + dmaOffset;     /* what the device gets */
```

Ask once, when the driver starts.  **Preset the variable to 0:** a `pcie.library` that does not
know the tag leaves it as it is, and 0 is the right offset there.  Give the device both halves of
the sum.  If it takes 32-bit addresses alone, test that the sum fits.

### [pcie extension] — Which RAM the device reaches

A bridge's window may be smaller than the RAM.  `PRM_DMAWindow` gives its bounds in 68K addresses.
emu68-common has the structure for both answers and the calls that use it (`dma_mem.h`):

```c
struct dt_dma_window window = DT_DMA_WINDOW_ALL;    /* what a pcie.library without the tags leaves */
GetBoardAttrs(pd, PRM_DMAOffset, (ULONG)&window.offset,
                  PRM_DMAWindow, (ULONG)&window.start, TAG_DONE);

dma_mem_init(&ctx, SysBase);                        /* Emu68's RAM */
if (!dma_mem_limit(&ctx, &window, DMA_BUS_64BIT))   /* DMA_BUS_32BIT for a device with 32-bit addresses */
    return FALSE;                                   /* the device reaches none of it */
pool = dma_pool_create(&ctx);
```

The pool then gives RAM the device reaches, and `dma_addr_reachable()` tells which of a caller's
buffers it does.  Copy the others through a buffer from the pool.  Of a bridge with several windows
the tag reports the first.

### [openpci] — Legacy allocation

```c
APTR dmaBuf = pci_allocdma_mem(bufSize, MEM_NONCACHEABLE);  /* LVO -162 */
if (!dmaBuf)
    return ERROR_NO_MEMORY;
/* … */
pci_freedma_mem(dmaBuf, bufSize);   /* LVO -168 */
```

Both allocation functions return cache-line-aligned Fast RAM (`DMA_ALIGN_MIN`) that every
device reaches, or NULL.  DMA
transfers require the buffer to be aligned to this boundary; this is the only difference
from `AllocMem(MEMF_FAST)`.  The flags argument is currently ignored — all allocations
come from the shared DMA pool.

> **Note:** Only Fast RAM provided by Emu68 is DMA-capable.  Chip RAM and any Fast RAM
> not mapped by Emu68 is not accessible by the PCIe DMA engine and must not be used as
> a DMA buffer.

> **Note:** PCIe on PI4/CM4 is not cache coherent. Use CachePreDMA()/CachePostDMA()

### [openpci v3] — Per-board allocation

```c
APTR dmaBuf = AllocateDMAMemoryForBoard(pd, bufSize, MEM_NONCACHEABLE);  /* LVO -222 */
ReleaseDMAMemoryForBoard(pd, dmaBuf, bufSize);                           /* LVO -228 */
```

### Flags

| Flag | Value | Meaning |
|---|---|---|
| `MEM_PCI` | 0x1 | On the PCI bus (always implied) |
| `MEM_NONCACHEABLE` | 0x2 | Memory must not be cached by the 68K side |
| `MEM_24BITDMA` | 0x4 | Hint: 24-bit DMA address required; no-op on the Pis |

Use `MEM_NONCACHEABLE` for any buffer the device writes into and the CPU reads out of,
unless your driver performs explicit cache invalidation.

---

## 11. Address Translation

A Pi has two distinct address spaces that require translation:

- **BAR windows** — PCIe MMIO windows are assigned high PCI bus addresses.  The ARM MMU
  maps them down into the 32-bit 68K address space.  The library stores both the 68K
  virtual address (`virt_addr`) and the PCI bus address (`bus_addr`) for each BAR;
  offset arithmetic translates between them.
- **DMA / Fast RAM** — the bus address is the 68K address plus `PRM_DMAOffset` (§10), which is
  0 on every Pi so far.  The library knows which blocks of Fast RAM a device reaches.

### [openpci] — `pci_logic_to_physic_addr()` / `pci_physic_to_logic_addr()`

```c
/* 68K logical (emu68 virtual) → PCI bus address */
APTR pciBusAddr = pci_logic_to_physic_addr(logicalAddr, pd);  /* LVO -174 */

/* PCI bus address → 68K logical */
APTR logicalAddr = pci_physic_to_logic_addr(pciBusAddr, pd);  /* LVO -180 */
```

Both functions:
1. Check whether the address falls within any BAR MMIO window and apply the window's
   offset to translate between 68K virtual and PCI bus address.
2. Check whether the address falls within a block of Fast RAM the device reaches, and apply
   the DMA offset.
3. Return **NULL** if `dev` is NULL or the address does not fall within any known range.  That
   includes RAM and BARs whose PCI address needs more than 32 bits, as the calls return a pointer:
   use `PRM_DMAOffset` for DMA in new drivers.

---

## 12. PCIe Extensions [pcie extension]

These functions are not available through the `openpci.library` shim.

### Capability discovery

```c
ULONG capOffset = FindCapability(pd, PCI_CAP_ID_MSI);   /* LVO -258 */
if (!capOffset)
    return ERROR_NO_MSI;

/* Extended capabilities (offset >= 0x100) */
ULONG extOffset = FindExtCapability(pd, PCI_EXT_CAP_ID_AER);  /* LVO -264 */
```

Returns the byte offset within config space, or 0 if not found.

### Function Level Reset

```c
LONG result = FLR(pd);   /* LVO -282; PCIE_OK on success, else PCIE_ERR_* */
```

`FLR()` returns `PCIE_OK` only if the device advertises FLR support in its capabilities,
otherwise `PCIE_ERR_NOTSUPP` (or `PCIE_ERR_INVAL` for a NULL device — see *Error codes* in
§9).  It waits for the device to recover before returning.

---

## 13. Worked Example: USB xHCI Driver

This section shows the complete PCIe lifecycle as implemented in `emu68-xhci-driver`.
Source files: `xhci.device/src/device.c` (library open), `xhci.device/src/unit.c`
(device discovery and BAR access), `xhci.device/src/irq.c` (interrupt handling).

### Step 1 — Open the library (device.c)

```c
base->pcieBase = OpenLibrary("pcie.library", 3);
if (!base->pcieBase)
    return -1;

struct Library *pcielibBase = base->pcieBase;
if (!pci_bus())               /* non-zero while a bus is up */
{
    CloseLibrary(base->pcieBase);
    return -1;
}
```

### Step 2 — Discover the device (unit.c)

```c
/* Find the Nth xHCI controller; unit 0 is the onboard one (devicetree path),
 * units 1+ are PCIe VL805 controllers. */
struct pci_dev *pd = NULL;
for (LONG i = 0; i < unitNumber; i++)
{
    pd = pci_find_class(0x0C0330, pd);  /* [openpci] LVO -96 */
    if (!pd) break;
}
if (!pd)
    return ERR_BAD_PARAMETERS;
```

### Step 3 — Validate with config space reads (unit.c)

```c
UBYTE revision  = pci_read_config_byte(PCI_REVISION_ID, pd);  /* [openpci] LVO -108 */
UBYTE prog_if   = pci_read_config_byte(PCI_CLASS_PROG, pd);
UBYTE subclass  = pci_read_config_byte(PCI_CLASS_DEVICE, pd);
UBYTE baseclass = pci_read_config_byte(PCI_CLASS_DEVICE + 1, pd);
ULONG mcuFw     = pci_read_config_long(0x50, pd);
```

### Step 4 — Claim exclusive ownership (unit.c)

```c
if (!SetBoardAttrs(pd, PRM_BoardOwner, (ULONG)&base->device.dd_Library.lib_Node, TAG_DONE))
{                                      /* [openpci v3] LVO -216 */
    Kprintf("[xhci] device already owned\n");
    return ERR_BAD_PARAMETERS;
}
```

On failure, roll back immediately:

```c
/* If a later step fails: */
SetBoardAttrs(pd, PRM_BoardOwner, 0UL, TAG_DONE);
```

### Step 5 — Access BAR0 registers (unit.c)

```c
/* base_address[0] is already a 68K virtual pointer — no mapping needed */
struct xhci_hccr *hccr = (struct xhci_hccr *)pd->base_address[0];
if (!hccr)
    return -EIO;

struct xhci_hcor *hcor = (struct xhci_hcor *)
    ((uintptr_t)hccr + HC_LENGTH(mmio_read32(&hccr->cr_capbase)));
```

### Step 6 — Enable bus mastering (unit.c)

```c
pci_set_master(pd);   /* [openpci] LVO -144 */
```

### Step 7 — Enable interrupts (MSI-X / MSI / INTx) (irq.c)

```c
ULONG flags = PCI_IRQ_INTX;
if (DEVICE_USE_MSI)  flags |= PCI_IRQ_MSI;
if (DEVICE_USE_MSIX) flags |= PCI_IRQ_MSIX;

/* Best available of MSI-X -> MSI -> INTx; one vector. */
LONG nvec = AllocIntVectors(pd, 1, 1, flags);  /* [pcie extension] LVO -342 */
if (nvec < 1)
    return -1;                                  /* pcie_strerror(nvec) gives the reason */

if (AddIntVectorServer(pd, 0, &unit->irq_isr) != PCIE_OK) {  /* LVO -354 */
    FreeIntVectors(pd);                         /* LVO -348 */
    return -1;
}
```

### Step 8 — ISR masking pattern (irq.c)

The interrupt server masks the source and signals the UnitTask; the task drains the device
and unmasks.  With MSI or MSI-X, mask the vector (`MaskIntVector`, a register write inside
the Pi); with INTx, mask at *your device's* own mask register, which deasserts the pin.
A device mask register that gates every interrupt type is fine for all three.  See §9
("Quieting the interrupt from the server").

```c
/* Interrupt server */
if (unit->itype != PCI_IRQ_INTX)        /* from GetIntVectorType() at attach */
    MaskIntVector(pd, 0);               /* LVO -366 */
else
    device_irq_mask(unit);              /* your device's mask register */
Signal(unit->task, 1UL << unit->irq_signal);
return 1;

/* UnitTask, after processing: fires again if events arrived while masked */
if (unit->itype != PCI_IRQ_INTX)
    UnmaskIntVector(pd, 0);             /* LVO -372 */
else
    device_irq_unmask(unit);
```

### Step 9 — Teardown (unit.c)

```c
/* In UnitClose(), last-opener path: */
RemIntVectorServer(pd, 0, &unit->irq_isr);  /* [pcie extension] LVO -360 */
FreeIntVectors(pd);                          /* LVO -348 */

SetBoardAttrs(pd, PRM_BoardOwner, 0UL, TAG_DONE);  /* [openpci v3] LVO -216 */
/* CloseLibrary() happens at device expunge */
```

---

## 14. The Forwarders: openpci.library and bcmpcie.library

Both are thin libraries that open `pcie.library` on first use and pass every call on through
naked Motorola 68K trampolines: a jump to the same LVO, registers untouched.  A `pci_dev`
pointer means the same through all three, so programs using different names can share the bus.

**`bcmpcie.library`** is the name `pcie.library` had before 3.0.  It forwards every call (LVO
-30 to -378) and carries the same version, so a driver built against 2.x runs unchanged.  It
must replace a 2.x `bcmpcie.library` wherever `pcie.library` is installed: the old file is the
whole driver, and two drivers would set up the same hardware.

**`openpci.library`** offers the API of the Amiga PCI bridgeboards' library.  It exposes:

- All **[openpci]** functions (LVO -30 to -192).
- All **[openpci v3]** functions (LVO -204 to -252).

It does **not** expose any **[pcie extension]** function (LVO -258 and above).
In particular, the following are **unavailable** through it:

- `FindCapability()`, `FindExtCapability()`, `FLR()`
- `AllocIntVectors()` and the other interrupt-vector calls; `EnableMSI()`, `DisableMSI()`
- `MaskMSI()`, `UnmaskMSI()`, `CheckSetINTxMask()`
- Extended config space (`ReadExtConfigByte/Word/Long()`, `WriteExtConfigByte/Word/Long()`)

Drivers that need any of these must open `pcie.library` directly.

It exists for applications that call `OpenLibrary("openpci.library", …)` and expect the classic
openpci interface.  That makes it useful for utilities such as `identify.library` and similar
openpci-oriented tools, but it should still be treated as a targeted compatibility
layer rather than a blanket guarantee for every legacy PCI driver.

---

## 15. Limitations and Roadmap

### Current limitations

- **Broadcom bridges only.**  Modules exist for the BCM2711 and the BCM2712.  Another SoC
  needs a host-bridge module of its own (§16).
- **One bridge in use.**  The library keeps a list of bridges and numbers their buses one
  after the other, but no machine so far has two that a module takes.
- **BARs are placed below 4 GiB.**  The library works with 64-bit PCI addresses, but puts no BAR
  above 4 GiB on the bus.  DMA addresses may have 64 bits (`PRM_DMAOffset`), but the address
  translation calls of §11 have 32.
- **DMA reaches the first 2 GiB of RAM at most,** which is all the RAM the 68K has.  Ask for
  `PRM_DMAWindow`.
- **Fixed bus topology on Raspberry Pi 4.**  One root port, one PCIe-to-PCIe bridge,
  one endpoint slot.  There is no multi-root or hotplug support.  On the CM4 a PCIe
  switch or downstream bridge board can be attached to the exposed connector, providing
  additional slots; each still enumerates under the same single root port.
- **No IO space — hardware limitation.**  The Broadcom bridge has no IO aperture;
  IO BARs are left unassigned.

---

## 16. Writing a Host-Bridge Module

This section is for adding a PCIe host bridge, not for writing a device driver.

A module is an AmigaOS library (ROM-able, `RTF_AUTOINIT | RTF_COLDSTART`, priority -41) with
the seven calls of `sfd/pcihostbridge.sfd`; `<libraries/pcihostbridge.h>` documents them and
the structure they share.  `pcie.library` is the only caller.

**How it is found.**  At its first open, `pcie.library` walks the device tree for nodes with
`device_type = "pci"`.  It skips one whose `status` is `disabled`, or `reserved` as the Pi 5's
bridge to the RP1 can be, with all the nodes below it.  For each string of such a node's `compatible`
property it drops the vendor prefix and opens `<rest>.hostbridge`: `brcm,bcm2711-pcie` gives
`bcm2711-pcie.hostbridge`.  The first module whose `HBAttach(node)` returns a bridge has the
node.  Name your module after the node it drives and return NULL for a node you do not want.

| LVO | Call | What it does |
|---|---|---|
| -30 | `HBAttach(node)` | Bring the bridge up (reset, windows, link) and return its `struct PCIHostBridge`, or NULL |
| -36 | `HBDetach(hb)` | Quiesce, power the port down, free everything |
| -42 | `HBMapConfig(hb, bus, devfn)` | Pointer to that function's 4 KiB of configuration space, or NULL when it cannot be reached; valid until the next call |
| -48 | `HBBusReady(hb)` | The library has enumerated the bus, and the BARs have their addresses |
| -54 | `HBAddIntServer(hb, source, isr)` | Attach an Exec interrupt server to an interrupt source and enable it |
| -60 | `HBRemIntServer(hb, source, isr)` | Disable the source and detach |
| -66 | `HBSetIntMask(hb, source, masked)` | Gate a message source; callable from an interrupt server |

`struct PCIHostBridge` describes the bridge as data, filled once in `HBAttach` and read-only
afterwards: the outbound windows (where device BARs go, with the 68k address of each), the
inbound windows (the RAM a device may reach, with the 68k address of each), the bus numbers it
decodes (`hb_FirstBus` is the root bus, as in the node's `bus-range`), and its message
interrupts: how many slots, and the address and first data value a device must write to raise
one.  Slot *n* is data value `hb_MsgData + n`.

On some machines the messages can also go to an interrupt controller outside the bridge, which has a
driver in `interrupt.library`.  The device tree's `msi-parent` refers to it.  The bridge then only
forwards the devices' writes.  If the bridge can do that, the module programs it in `HBAttach` and
sets two fields:

- `hb_MsgBlock`: the device-tree node of the interrupt controller;
- `hb_MsgWindow`: the PCI addresses that the bridge forwards to it.

The library then allocates the messages with `AllocInterruptMessages()` and adds the drivers'
servers in `interrupt.library` itself, so it does not call `HBAddIntServer(PCIHB_INT_MSG(...))`.  It
falls back to the bridge's slots if `interrupt.library` does not open, has no driver for the node, or
allocates a message whose address is outside the window.  The choice is made once per bridge.  A
module therefore always provides its own slots too, if it has any.

There must be at least one inbound window, or the library refuses the bridge.  The bus address
minus the 68k address of the first is the offset drivers get as `PRM_DMAOffset`, so it has to be
the same in all of them.

**A module and the library need not be of the same age.**  Set `hb_StructSize` to
`sizeof(struct PCIHostBridge)` and clear every field you do not use.  Then:

| What a later version adds | Older module, newer library | Newer module, older library |
|---|---|---|
| A field, at the end of the structure | The library reads 0, which means what the module does without it | The library does not see it |
| A flag in `hb_Flags` | Not set | The library refuses the bridge and calls `HBDetach`, as it cannot do what the flag asks |
| A kind of outbound window in `pw_Flags` | Not used | The library leaves the window out |
| A call, at the end of the SFD | The library sees from `lib_NegSize` that the module lacks it, and does without | Never called |

So if a library that does not know your new field would do harm, the field needs a flag as well.
`struct PCIWindow` never changes, because the windows are arrays.

**Keeping the firmware's setup.**  `PCIHBF_KEEP_SETUP` in `hb_Flags` is for a machine whose firmware
has set up the buses and the devices.  The library then assigns nothing:

- It keeps the bus numbers and the windows of the PCI-to-PCI bridges.  A bridge without valid bus
  numbers is listed, but what is behind it is not found.  The same goes for a bridge whose memory
  decoding is off and has to stay off, because a BAR of its own is not usable.
- It keeps the BARs.  One whose address is 0, or in none of the bridge's outbound windows, is not used.
  So report every window the firmware placed BARs in, also one above 4 GiB on the bus: the 68K reaches
  those BARs through `pw_Virtual`, and only `pci_logic_to_physic_addr()` has no answer for them.
- To learn the size of a device's BARs it writes all ones to them and then the old values.  Meanwhile
  the device decodes no address and interrupts are disabled, so `HBMapConfig` must not wait or need an
  interrupt.  A device that Emu68 or the firmware is using must bear that, have its sizes in the device
  tree (below), or stay out of the configuration space the module shows.
- It switches MSI and MSI-X off in every device.  A driver switches them on again.
- It switches address decoding on where all BARs of the kind have an address, and bus mastering in the
  PCI-to-PCI bridges.  A device's own bus mastering stays as it is until the driver calls
  `pci_set_master()`.

`HBAttach` must not reset the bridge then, nor `HBDetach` switch it off.

**BAR sizes from the device tree.**  If a device must not have its BARs written to, the firmware or the
loader can put their sizes in the tree.  The library then reads them there, and the module has nothing
to do.  The form is that of the PCI bus binding to Open Firmware: a node for the device below the host
bridge's, or below that of the PCI-to-PCI bridge it is behind.  An xHCI controller, device 2 on bus 0,
with a 64-bit BAR of 16 KiB at 0x2_12000000:

```dts
usb@2 {
    reg = <0x00001000 0 0  0 0>,                            /* bus 0, device 2, function 0 */
          <0x03001010 0 0  0 0x4000>;                       /* the BAR in register 0x10, and its size */
    assigned-addresses = <0x83001010 0x2 0x12000000  0 0x4000>; /* and its address */
};
```

- `reg` has every BAR of the device, `assigned-addresses` those that have an address.  Both have to be
  there, with the same sizes.
- The library compares this with the device, by reading only: the addresses are those in the BARs, each
  is a multiple of its size, and no BAR reaches out of the windows of the bridges that lead to it or
  into another device's addresses.  A size that is too small, or too large with nothing beside the BAR,
  passes unnoticed.
- If anything does not fit, it logs that and sizes the whole device by writing.  A device without these
  properties is sized without a message.  So the tree cannot forbid the writes; a wrong one is as good
  as none.
- The other changes in the list above are made in any case.

What stays on which side:

- **The library** does everything that is PCI: enumeration, BARs, the INTx pin swizzle through
  bridges, allocating messages, programming a device's MSI or MSI-X capability, and
  which server serves which vector.  It reads and writes configuration space itself through
  the pointer `HBMapConfig` returns, under its semaphore.
- **The module** does everything that is the bridge: its registers, its device-tree node, the
  interrupt controller lines behind `PCIHB_INT_PIN(devfn, pin)` and `PCIHB_INT_MSG(slot)`,
  and delivering a message interrupt to the server bound to its slot (called as an Exec
  interrupt server with the slot number in D0).

A bridge with standard flat configuration space (ECAM) and firmware that has already set it up
needs little more than the device-tree reading: `HBMapConfig` is one address calculation.  The
Broadcom modules are the worked example: `hostbridge/brcmstb/` is the shared bridge code,
`hostbridge/bcm2711/` and `hostbridge/bcm2712/` what each SoC does its own way, and
`hostbridge/support/` device-tree helpers any module can link.

Limits of the interface as it stands: a message is one address and a data value per slot, which
fits a demultiplexer in the bridge or a GICv2m frame but not a GICv3 ITS; the library uses at
most 32 message slots per bridge; the library itself places BARs below 4 GiB on the bus only.

---

## CMake Integration

Add the following to your driver's `CMakeLists.txt`:

```cmake
find_package(Emu68PCIe 3.0 REQUIRED)
target_link_libraries(my_driver PRIVATE Emu68PCIe::pcie_headers)
```

The `pcie_headers` target provides the public header search paths
(`<libraries/pcie.h>`, `<libraries/openpci.h>`, `<libraries/pcitags.h>`,
`<libraries/pci_constants.h>`, `<libraries/pci_ids.h>`, generated proto/clib/inline headers).

The library itself is opened at runtime with `OpenLibrary()` — there is no import
library to link against.
