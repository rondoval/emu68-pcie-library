/* SPDX-License-Identifier: MPL-2.0 OR GPL-2.0+ */
/*
 * pcie.library's public constants.  proto/pcie.h includes this header.
 */

#ifndef LIBRARIES_PCIE_H
#define LIBRARIES_PCIE_H

/*
 * pci_bus() returns this while a PCI Express bus is up, and 0 otherwise.  It
 * is one of the bus flags of openpci.library's pci_bus(), for programs written
 * for that library.  A program that has opened pcie.library needs no more than
 * "non-zero".  (Before 3.0 the flag was called BCM2711PCIeBus, after the first
 * SoC the library ran on; libraries/openpci.h keeps that name for old sources.)
 */
#define EmuPCIeBus 0x80

/*
 * Interrupt types: the flags AllocIntVectors() takes and the value
 * GetIntVectorType() returns.  A type is attempted only when its bit is set,
 * in priority order MSI-X -> MSI -> INTx.  Omit a bit to forbid that type
 * (e.g. drop PCI_IRQ_MSIX to disable MSI-X).
 */
#define PCI_IRQ_INTX      (1UL << 0) /* legacy INTx pin */
#define PCI_IRQ_MSI       (1UL << 1) /* message-signalled interrupts */
#define PCI_IRQ_MSIX      (1UL << 2) /* extended message-signalled interrupts */
#define PCI_IRQ_ALL_TYPES (PCI_IRQ_INTX | PCI_IRQ_MSI | PCI_IRQ_MSIX)

/*
 * A tag of GetBoardAttrsA() beside those of libraries/pcitags.h, get only: what
 * to add to the 68k address of a byte of RAM to get the address the device uses
 * for it.  ti_Data points to 64 bits, ULONG[2] with the high longword first
 * (bus_addr_t of emu68-common); the sum has 64 bits too.
 *
 *     bus_addr_t dma_offset = 0;
 *     GetBoardAttrs(dev, PRM_DMAOffset, (ULONG)&dma_offset, TAG_DONE);
 *
 * It holds for all the RAM the device reaches.  A pcie.library that does not know the
 * tag leaves the variable alone; its offset is 0.  A device that takes 32-bit
 * addresses alone needs a test that the sum fits.
 *
 * PRM_PCIToHostOffset is something else: it leads from a PCI address in the
 * memory window, where the BARs are, to the 68k address.
 */
#define PRM_DMAOffset 0x6EDA0100

/*
 * The tag that goes with it, get only: which RAM the device reaches.  ti_Data
 * points to ULONG[2], the first 68k address and the end, exclusive; an end of
 * 0xFFFFFFFF stands for 4 GiB.  These are the first two members of emu68-common's
 * struct dt_dma_window (devtree.h), and the third takes the offset:
 *
 *     struct dt_dma_window window = DT_DMA_WINDOW_ALL;
 *     GetBoardAttrs(dev, PRM_DMAOffset, (ULONG)&window.offset,
 *                        PRM_DMAWindow, (ULONG)&window.start, TAG_DONE);
 *
 * The bounds may include addresses with no RAM.  A device must never get the address
 * of memory outside them: the driver copies such data to RAM inside.  A pcie.library
 * that does not know the tag leaves the variable alone; its window holds all
 * of Emu68's RAM.
 */
#define PRM_DMAWindow 0x6EDA0101

#endif /* LIBRARIES_PCIE_H */
