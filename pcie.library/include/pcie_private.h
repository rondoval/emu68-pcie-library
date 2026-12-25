// SPDX-License-Identifier: GPL-2.0-only

#ifndef _PCIE_PRIVATE_H
#define _PCIE_PRIVATE_H

#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <exec/interrupts.h>
#include <exec/memory.h>

#define __NOLIBBASE__
#define EXEC_BASE_NAME SysBase /* a local in every function, from its context's sysBase */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#include <proto/exec.h>
#endif

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <types.h>
#include <debug.h>
#include <timing.h>
#include <dma_mem.h>
#include <libraries/openpci.h>
#include <libraries/pcitags.h>
#include <libraries/pcie_errors.h>
#include <pci_types.h>

#if defined(__INTELLISENSE__)
#define asm(x)
#define __attribute__(x)
#endif

/* These are overridden by cmake */
#ifndef LIBRARY_NAME
#define LIBRARY_NAME "pcie.library"
#endif

#ifndef LIBRARY_IDSTRING
#define LIBRARY_IDSTRING "pcie.library 3.0"
#endif

#ifndef LIBRARY_VERSION
#define LIBRARY_VERSION 1
#endif

#ifndef LIBRARY_REVISION
#define LIBRARY_REVISION 0
#endif

/* Above xhci.device (-42) and nvme.device (-43), which OpenLibrary() us from their
 * own resident init - residents are initialised in descending priority order, so at
 * the old value of 0 this library came up *after* its callers.  Harmless while it was
 * only ever LoadSeg'd from disk on demand, fatal in a ROM where nvme.device probes and
 * mounts the boot disk from InitResident.
 *
 * The negative value is the other half.  Everything we need - devicetree.resource,
 * gic400.library (MSI), mailbox.resource (VL805 reset), and 68040.library's
 * CachePreDMA patch - lives in Emu68's own Z3 board ROM, and those romtags are not in
 * the Kickstart's resident list at all: `romboot` (-40) walks the ConfigDev chain,
 * finds the romtag in the board's diag area, and SetCurrentBinding + InitResident's it.
 * "diag init" (105) only relocates diag areas; it initialises nothing.  So the Emu68
 * module window opens at -40 and no ROM module that depends on it can sit above that.
 * The whole ROM set is banded -41..-49, between romboot and the boot menu (-50).
 * Loading from disk is unaffected: RamLib calls InitResident directly and ignores
 * this field. */
#ifndef LIBRARY_PRIORITY
#define LIBRARY_PRIORITY (-41)
#endif

/*
 * The pcie.library base structure.
 *
 * The host bridges are attached and their buses enumerated on first LibOpen,
 * and detached when lib_OpenCnt drops back to zero.
 */
struct PCIELibBase {
    struct Library          libNode;
    ULONG                   segList;
    struct ExecBase        *sysBase;        /* from LibInit's a6; the controller copies it */
    struct clock            clock;          /* from the device tree at the first open; the controller copies it */

    struct SignalSemaphore  semaphore;      /* protects all mutable state */

    struct MinList          controllers;   /* struct pci_controller, one per attached host bridge,
                                            * in bus-number order */

    /*
     * Linked list of struct pci_dev nodes (public openpci type).
     * Built on first open; head->next chains all enumerated devices.
     * pci_dev.reserved is re-used as a back-pointer to struct pci_device.
     */
    struct pci_dev         *devListHead;   /* first pci_dev, or NULL */

    BOOL                    ctrlReady;     /* TRUE while at least one host bridge is up */
    struct dma_mem_ctx      dma_ctx;       /* the Emu68 RAM every device reaches; backs dmaPool */
    struct dma_pool        *dmaPool;       /* region-restricted DMA pool (Emu68 RAM) for DMA buffers */
};

/* Extract the internal pci_device pointer stored in pci_dev.reserved. */
static inline struct pci_device *pcie_dev_from_openpci(const struct pci_dev *dev)
{
    return (struct pci_device *)dev->reserved;
}

/* pcie_main.c: the RAM the devices behind @ctrl reach, for PRM_DMAWindow */
struct dt_dma_window;
void pcie_ctrl_dma_window(const struct pci_controller *ctrl, struct dt_dma_window *window);

/* Forward declaration for Hook pointer parameters (utility/hooks.h not required). */
struct Hook;

/* -----------------------------------------------------------------------
 * pcie_irq.c — interrupt registration, MSI setup/teardown, ISR-safe ctrl
 * ----------------------------------------------------------------------- */
/* New typed / multi-vector interrupt API */
LONG LibAllocIntVectors(struct pci_dev *dev asm("a0"), ULONG min asm("d0"), ULONG max asm("d1"), ULONG flags asm("d2"), struct PCIELibBase *base asm("a6"));
void LibFreeIntVectors(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
LONG LibAddIntVectorServer(struct pci_dev *dev asm("a0"), ULONG vec asm("d0"), struct Interrupt *isr asm("a1"), struct PCIELibBase *base asm("a6"));
void LibRemIntVectorServer(struct pci_dev *dev asm("a0"), ULONG vec asm("d0"), struct Interrupt *isr asm("a1"), struct PCIELibBase *base asm("a6"));
BOOL LibMaskIntVector(struct pci_dev *dev asm("a0"), ULONG vec asm("d0"), struct PCIELibBase *base asm("a6"));
BOOL LibUnmaskIntVector(struct pci_dev *dev asm("a0"), ULONG vec asm("d0"), struct PCIELibBase *base asm("a6"));
ULONG LibGetIntVectorType(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));

/* Obsolete compat API (single-vector MSI/INTx; never MSI-X) */
BOOL LibAddIntServer(struct Interrupt *isr asm("a0"), struct pci_dev *dev asm("a1"), struct PCIELibBase *base asm("a6"));
void LibRemIntServer(struct Interrupt *isr asm("a0"), struct pci_dev *dev asm("a1"), struct PCIELibBase *base asm("a6"));
LONG LibEnableMSI(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void LibDisableMSI(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void LibMaskMSI(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void LibUnmaskMSI(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
BOOL LibCheckSetINTxMask(struct pci_dev *dev asm("a0"), BOOL mask asm("d0"), struct PCIELibBase *base asm("a6"));

/* -----------------------------------------------------------------------
 * pcie_io.c — I/O port, config-space read/write, memory copy
 * ----------------------------------------------------------------------- */
UBYTE LibPCIInb(APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibPCIOutb(UBYTE val asm("d0"), APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
UWORD LibPCIInw(APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibPCIOutw(UWORD val asm("d0"), APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
ULONG LibPCIInl(APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibPCIOutl(ULONG val asm("d0"), APTR addr asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibPCIToHostCpy(APTR src asm("a0"), APTR dst asm("a1"), ULONG sz asm("d0"), struct PCIELibBase *base asm("a6"));
void  LibHostToPCICpy(APTR src asm("a0"), APTR dst asm("a1"), ULONG sz asm("d0"), struct PCIELibBase *base asm("a6"));
void  LibPCIToPCICpy(APTR src asm("a0"), APTR dst asm("a1"), ULONG sz asm("d0"), struct PCIELibBase *base asm("a6"));
UBYTE LibReadConfigByte(UBYTE reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
UWORD LibReadConfigWord(UBYTE reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
ULONG LibReadConfigLong(UBYTE reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteConfigByte(UBYTE reg asm("d0"), UBYTE val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteConfigWord(UBYTE reg asm("d0"), UWORD val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteConfigLong(UBYTE reg asm("d0"), ULONG val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
UBYTE LibReadExtConfigByte(ULONG reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
UWORD LibReadExtConfigWord(ULONG reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
ULONG LibReadExtConfigLong(ULONG reg asm("d0"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteExtConfigByte(ULONG reg asm("d0"), UBYTE val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteExtConfigWord(ULONG reg asm("d0"), UWORD val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibWriteExtConfigLong(ULONG reg asm("d0"), ULONG val asm("d1"), struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));

/* -----------------------------------------------------------------------
 * pcie_mem.c — DMA allocation, address translation, BAR mapping, regions
 * ----------------------------------------------------------------------- */
APTR LibAllocDMAMem(ULONG size asm("d0"), ULONG flags asm("d1"), struct PCIELibBase *base asm("a6"));
void LibFreeDMAMem(APTR buf asm("a0"), ULONG size asm("d0"), struct PCIELibBase *base asm("a6"));
APTR LibAllocDMAForBoard(struct pci_dev *dev asm("a0"), ULONG size asm("d0"), ULONG flags asm("d1"), struct PCIELibBase *base asm("a6"));
void LibReleaseDMAForBoard(struct pci_dev *dev asm("a0"), APTR mem asm("a1"), ULONG size asm("d0"), struct PCIELibBase *base asm("a6"));
APTR LibLogicToPhysic(APTR addr asm("a0"), struct pci_dev *dev asm("a1"), struct PCIELibBase *base asm("a6"));
APTR LibPhysicToLogic(APTR addr asm("a0"), struct pci_dev *dev asm("a1"), struct PCIELibBase *base asm("a6"));
BOOL LibAddMemHandler(struct pci_dev *dev asm("a0"), struct Hook *hk asm("a1"), BYTE pri asm("d0"), struct PCIELibBase *base asm("a6"));
BOOL LibRemMemHandler(struct pci_dev *dev asm("a0"), struct Hook *hk asm("a1"), struct PCIELibBase *base asm("a6"));
APTR LibObtainPCIRegion(struct pci_dev *dev asm("a0"), ULONG region asm("a1"), ULONG size asm("d0"), struct PCIELibBase *base asm("a6"));
void LibReleasePCIRegion(struct pci_dev *dev asm("a0"), APTR addr asm("a1"), struct PCIELibBase *base asm("a6"));

/* -----------------------------------------------------------------------
 * pcie_find.c — linked-list traversal and tag-based device search
 * ----------------------------------------------------------------------- */
struct pci_dev *LibFindDevice(UWORD vendor asm("d0"), UWORD device asm("d1"), struct pci_dev *prev asm("a0"), struct PCIELibBase *base asm("a6"));
struct pci_dev *LibFindClass(ULONG devclass asm("d0"), struct pci_dev *prev asm("a0"), struct PCIELibBase *base asm("a6"));
struct pci_dev *LibFindSlot(UBYTE bus asm("d0"), ULONG devfn asm("d1"), struct PCIELibBase *base asm("a6"));
struct pci_dev *LibFindBoardA(struct pci_dev *prev asm("a0"), struct TagItem *tags asm("a1"), struct PCIELibBase *base asm("a6"));
ULONG LibFindCapability(struct pci_dev *dev asm("a0"), UBYTE cap asm("d0"), struct PCIELibBase *base asm("a6"));
ULONG LibFindExtCapability(struct pci_dev *dev asm("a0"), UWORD cap asm("d0"), struct PCIELibBase *base asm("a6"));

/* -----------------------------------------------------------------------
 * pcie_board.c — device reservation and board attribute access/mutation
 * ----------------------------------------------------------------------- */
BOOL  LibObtainCard(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
void  LibReleaseCard(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
LONG  LibFLR(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
BOOL  LibSetMaster(struct pci_dev *dev asm("a0"), struct PCIELibBase *base asm("a6"));
ULONG LibGetBoardAttrsA(struct pci_dev *dev asm("a0"), struct TagItem *tags asm("a1"), struct PCIELibBase *base asm("a6"));
BOOL  LibSetBoardAttrsA(struct pci_dev *dev asm("a0"), struct TagItem *tags asm("a1"), struct PCIELibBase *base asm("a6"));

#endif /* _PCIE_PRIVATE_H */
